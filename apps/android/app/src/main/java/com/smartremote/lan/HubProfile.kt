package com.smartremote.lan

import android.content.Context
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import android.util.Base64
import org.json.JSONObject
import java.security.KeyStore
import java.security.MessageDigest
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.Mac
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec

internal object HubNative {
    init { System.loadLibrary("smartremote") }
    external fun open(fd: Int, pin: ByteArray): Long
    external fun read(handle: Long, buffer: ByteArray): Int
    external fun write(handle: Long, bytes: ByteArray): Boolean
    external fun close(handle: Long)
    external fun exchange(privateKey: ByteArray, peer: ByteArray?): ByteArray?
}

internal class Identity(master: SecretKey, pin: String, user: String) {
    private val mac = Mac.getInstance("HmacSHA256").apply { init(master) }
    private fun derive(scope: String) = mac.doFinal(("SmartRemote/" + scope).toByteArray())
    val installation = derive("installation/" + pin).hex()
    private val privateKey = derive("x25519/" + pin + "/" + user)
    private val publicKey = checkNotNull(HubNative.exchange(privateKey, null))
    private val token = derive("token/" + pin + "/" + user)
    val id = MessageDigest.getInstance("SHA-256").digest(token + publicKey).hex()

    fun identify(request: JSONObject): JSONObject = request
        .put("installation", installation).put("token", token.hex()).put("pub", publicKey.hex())
        .put("platform", "android").put("canHost", false)

    @Synchronized fun session(sid: String, peer: String, pub: String, salt: String): ByteArray {
        val key = pub.bytes32()
        require(!key.contentEquals(publicKey) && privateKey.any { it != 0.toByte() })
        val shared = checkNotNull(HubNative.exchange(privateKey, key))
        return try { desktopKey(shared, salt.bytes32(), sid, peer, id) } finally { shared.fill(0) }
    }

    @Synchronized fun clear() {
        privateKey.fill(0)
        token.fill(0)
    }
}

internal class SavedLogin(val profile: AccountState, val ticket: String)

// Called only on the serial account worker. The installation master never leaves
// Android Keystore. Preferences contain an authenticated envelope, never a password.
internal class HubProfile(private val context: Context) {
    private val prefs = context.getSharedPreferences("smartremote.account", Context.MODE_PRIVATE)
    private val store by lazy { KeyStore.getInstance("AndroidKeyStore").apply { load(null) } }

    private fun key(alias: String, hmac: Boolean): SecretKey {
        (store.getKey(alias, null) as? SecretKey)?.let { return it }
        val algorithm = if (hmac) KeyProperties.KEY_ALGORITHM_HMAC_SHA256 else KeyProperties.KEY_ALGORITHM_AES
        val usage = if (hmac) KeyProperties.PURPOSE_SIGN or KeyProperties.PURPOSE_VERIFY
            else KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT
        val spec = KeyGenParameterSpec.Builder(alias, usage).setKeySize(256)
        if (hmac) spec.setDigests(KeyProperties.DIGEST_SHA256)
        else spec.setBlockModes(KeyProperties.BLOCK_MODE_GCM).setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
        return KeyGenerator.getInstance(algorithm, "AndroidKeyStore").run {
            init(spec.build())
            generateKey()
        }
    }

    fun identity(state: AccountState) = Identity(key("sr.installation.v1", true), state.pin, state.user)

    fun describe(profile: AccountState, login: JSONObject) = addDeviceDetails(context, profile, login)

    fun load(): SavedLogin? {
        val raw = prefs.getString("sealed", null) ?: return null
        val blob = Base64.decode(raw, Base64.NO_WRAP)
        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
        cipher.init(Cipher.DECRYPT_MODE, key("sr.profile.v1", false), GCMParameterSpec(128, blob, 0, 12))
        val plain = cipher.doFinal(blob, 12, blob.size - 12)
        val obj = try { JSONObject(plain.decodeToString()) } finally { plain.fill(0) }
        val profile = AccountState(server = obj.getString("server"), pin = obj.getString("pin"),
            user = obj.getString("user"), name = obj.getString("name"), remember = obj.getBoolean("remember"))
        val ticket = obj.optString("ticket")
        check(endpoint(profile.server) == profile.server && validHex.matches(profile.pin) && validName(profile.name))
        check(ticket.isEmpty() || (profile.remember && validHex.matches(ticket)))
        return SavedLogin(profile, ticket)
    }

    fun save(profile: AccountState, ticket: String) {
        val obj = JSONObject().put("server", profile.server).put("pin", profile.pin).put("user", profile.user)
            .put("name", profile.name).put("remember", profile.remember).put("ticket", ticket)
        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
        cipher.init(Cipher.ENCRYPT_MODE, key("sr.profile.v1", false))
        check(cipher.iv.size == 12)
        val plain = obj.toString().toByteArray()
        val blob = try { cipher.iv + cipher.doFinal(plain) } finally { plain.fill(0) }
        check(prefs.edit().putString("sealed", Base64.encodeToString(blob, Base64.NO_WRAP)).commit())
    }

    fun forget() {
        check(prefs.edit().remove("sealed").commit())
    }
}
