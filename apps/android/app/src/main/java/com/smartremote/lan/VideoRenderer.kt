package com.smartremote.lan

import android.graphics.Bitmap
import android.graphics.SurfaceTexture
import android.opengl.EGL14 as EGL
import android.opengl.EGLConfig
import android.opengl.GLES11Ext.GL_TEXTURE_EXTERNAL_OES
import android.opengl.GLES20 as GL
import android.opengl.GLUtils
import android.opengl.Matrix
import android.os.Handler
import android.view.Surface
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.Semaphore
import java.util.concurrent.TimeUnit

/** A new identity for every window binding, including a resize of the same TextureView. */
internal class VideoTarget(val texture: SurfaceTexture, val width: Int, val height: Int)

/**
 * The decoder's consumer is a session-owned GL texture. The UI owns only a replaceable
 * EGL window. In the background we keep acquiring every output and retain the latest
 * image. No readback or fresh IDR is needed to repaint a stationary desktop.
 * All GL and EGL operations run on the video thread.
 */
internal class VideoRenderer(private val target: () -> VideoTarget?) {
    private val display = EGL.eglGetDisplay(EGL.EGL_DEFAULT_DISPLAY)
    private lateinit var config: EGLConfig
    private var context = EGL.EGL_NO_CONTEXT
    private var buffer = EGL.EGL_NO_SURFACE
    private var window = EGL.EGL_NO_SURFACE
    private var bound: VideoTarget? = null
    private var decoderTexture: SurfaceTexture? = null
    private var output: Surface? = null
    private val frameAvailable = Semaphore(0)
    private val matrix = FloatArray(16)
    private val vertices = ByteBuffer.allocateDirect(8 * 4).order(ByteOrder.nativeOrder())
        .asFloatBuffer().apply { put(floatArrayOf(-1f, -1f, 1f, -1f, -1f, 1f, 1f, 1f)); rewind() }
    private val textures = IntArray(2)
    private var avcProgram = 0
    private var bitmapProgram = 0
    private var active = 0

    fun open() {
        check(display != EGL.EGL_NO_DISPLAY && EGL.eglInitialize(display, null, 0, null, 0))
        val attributes = intArrayOf(
            EGL.EGL_SURFACE_TYPE, EGL.EGL_WINDOW_BIT or EGL.EGL_PBUFFER_BIT,
            EGL.EGL_RENDERABLE_TYPE, EGL.EGL_OPENGL_ES2_BIT,
            EGL.EGL_RED_SIZE, 8, EGL.EGL_GREEN_SIZE, 8, EGL.EGL_BLUE_SIZE, 8, EGL.EGL_ALPHA_SIZE, 8,
            EGL.EGL_NONE
        )
        val configs = arrayOfNulls<EGLConfig>(1)
        check(EGL.eglChooseConfig(display, attributes, 0, configs, 0, 1, IntArray(1), 0))
        config = checkNotNull(configs[0])
        context = EGL.eglCreateContext(
            display, config, EGL.EGL_NO_CONTEXT, intArrayOf(EGL.EGL_CONTEXT_CLIENT_VERSION, 2, EGL.EGL_NONE), 0
        )
        check(context != EGL.EGL_NO_CONTEXT)
        buffer = EGL.eglCreatePbufferSurface(
            display, config, intArrayOf(EGL.EGL_WIDTH, 1, EGL.EGL_HEIGHT, 1, EGL.EGL_NONE), 0
        )
        check(buffer != EGL.EGL_NO_SURFACE && EGL.eglMakeCurrent(display, buffer, buffer, context))
        GL.glGenTextures(2, textures, 0)
        initTexture(GL_TEXTURE_EXTERNAL_OES, textures[0])
        initTexture(GL.GL_TEXTURE_2D, textures[1])
    }

    fun decoderSurface(notifications: Handler): Surface {
        output?.let { return it }
        avcProgram = program(true)
        val texture = SurfaceTexture(textures[0])
        decoderTexture = texture
        texture.setOnFrameAvailableListener({ frameAvailable.release() }, notifications)
        return Surface(texture).also { output = it }
    }

    /** At most one buffer has been released to SurfaceTexture without being acquired. */
    fun acquireAvc() {
        check(frameAvailable.tryAcquire(1500, TimeUnit.MILLISECONDS))
        val texture = checkNotNull(decoderTexture)
        texture.updateTexImage()
        texture.getTransformMatrix(matrix)
        active = avcProgram
        check(GL.glGetError() == GL.GL_NO_ERROR)
    }

    fun uploadBitmap(image: Bitmap) {
        if (bitmapProgram == 0) bitmapProgram = program(false)
        GL.glBindTexture(GL.GL_TEXTURE_2D, textures[1])
        GLUtils.texImage2D(GL.GL_TEXTURE_2D, 0, image, 0)
        check(GL.glGetError() == GL.GL_NO_ERROR)
        Matrix.setIdentityM(matrix, 0)
        matrix[5] = -1f
        matrix[13] = 1f
        active = bitmapProgram
    }

    fun draw() {
        val next = target()
        // TextureView may resize in place on rotation. Reusing the old EGL
        // back buffer clips the first draw to the previous size. A stationary
        // desktop may have no subsequent frame to correct that mismatch.
        if (bound !== next) dropWindow()
        if (next == null || active == 0) return
        try {
            if (bound == null) {
                window = EGL.eglCreateWindowSurface(display, config, next.texture, intArrayOf(EGL.EGL_NONE), 0)
                check(window != EGL.EGL_NO_SURFACE)
                bound = next
                check(EGL.eglMakeCurrent(display, window, window, context))
                EGL.eglSwapInterval(display, 0)
            }
            if (target() !== next) return
            GL.glViewport(0, 0, next.width, next.height)
            GL.glUseProgram(active)
            if (active == avcProgram) {
                GL.glBindTexture(GL_TEXTURE_EXTERNAL_OES, textures[0])
            } else {
                GL.glBindTexture(GL.GL_TEXTURE_2D, textures[1])
            }
            GL.glUniformMatrix4fv(GL.glGetUniformLocation(active, "transform"), 1, false, matrix, 0)
            GL.glEnableVertexAttribArray(0)
            GL.glVertexAttribPointer(0, 2, GL.GL_FLOAT, false, 0, vertices)
            GL.glDrawArrays(GL.GL_TRIANGLE_STRIP, 0, 4)
            check(GL.glGetError() == GL.GL_NO_ERROR)
            if (target() === next) check(EGL.eglSwapBuffers(display, window))
        } catch (error: RuntimeException) {
            // TextureView may have released this particular native window during the swap.
            if (target() === next) throw error
            dropWindow()
        }
    }

    private fun dropWindow() {
        if (window == EGL.EGL_NO_SURFACE) return
        check(EGL.eglMakeCurrent(display, buffer, buffer, context))
        EGL.eglDestroySurface(display, window)
        window = EGL.EGL_NO_SURFACE
        bound = null
    }

    fun close() {
        output?.release()
        decoderTexture?.release()
        if (display == EGL.EGL_NO_DISPLAY) return
        EGL.eglMakeCurrent(display, EGL.EGL_NO_SURFACE, EGL.EGL_NO_SURFACE, EGL.EGL_NO_CONTEXT)
        if (window != EGL.EGL_NO_SURFACE) EGL.eglDestroySurface(display, window)
        if (buffer != EGL.EGL_NO_SURFACE) EGL.eglDestroySurface(display, buffer)
        if (context != EGL.EGL_NO_CONTEXT) EGL.eglDestroyContext(display, context)
        EGL.eglReleaseThread()
        EGL.eglTerminate(display)
    }

    private fun initTexture(kind: Int, id: Int) {
        GL.glBindTexture(kind, id)
        GL.glTexParameteri(kind, GL.GL_TEXTURE_MIN_FILTER, GL.GL_LINEAR)
        GL.glTexParameteri(kind, GL.GL_TEXTURE_MAG_FILTER, GL.GL_LINEAR)
        GL.glTexParameteri(kind, GL.GL_TEXTURE_WRAP_S, GL.GL_CLAMP_TO_EDGE)
        GL.glTexParameteri(kind, GL.GL_TEXTURE_WRAP_T, GL.GL_CLAMP_TO_EDGE)
    }

    private fun program(external: Boolean): Int {
        val id = GL.glCreateProgram()
        fun add(kind: Int, source: String) {
            val shader = GL.glCreateShader(kind)
            GL.glShaderSource(shader, source)
            GL.glCompileShader(shader)
            val status = IntArray(1)
            GL.glGetShaderiv(shader, GL.GL_COMPILE_STATUS, status, 0)
            check(status[0] == GL.GL_TRUE) { GL.glGetShaderInfoLog(shader) }
            GL.glAttachShader(id, shader)
            GL.glDeleteShader(shader)
        }
        add(GL.GL_VERTEX_SHADER, """
            attribute vec2 position;
            varying vec2 uv;
            uniform mat4 transform;
            void main() {
                gl_Position = vec4(position, 0.0, 1.0);
                uv = (transform * vec4(position * 0.5 + 0.5, 0.0, 1.0)).xy;
            }
        """)
        val extension = if (external) "#extension GL_OES_EGL_image_external : require" else ""
        val sampler = if (external) "samplerExternalOES" else "sampler2D"
        add(GL.GL_FRAGMENT_SHADER, """
            $extension
            precision mediump float;
            varying vec2 uv;
            uniform $sampler image;
            void main() { gl_FragColor = texture2D(image, uv); }
        """)
        GL.glBindAttribLocation(id, 0, "position")
        GL.glLinkProgram(id)
        val status = IntArray(1)
        GL.glGetProgramiv(id, GL.GL_LINK_STATUS, status, 0)
        check(status[0] == GL.GL_TRUE) { GL.glGetProgramInfoLog(id) }
        return id
    }
}
