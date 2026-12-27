package com.smartremote.lan

import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.io.IOException
import java.net.URI
import java.security.KeyPairGenerator
import java.security.MessageDigest
import java.security.Signature
import java.security.interfaces.RSAPublicKey
import java.util.Base64
import java.util.concurrent.CancellationException

class AndroidUpdateTest {
    companion object {
        private val keys = KeyPairGenerator.getInstance("RSA").apply { initialize(3072) }.generateKeyPair()
    }
    @get:Rule val folder = TemporaryFolder()
    private val bytes = "example-apk".toByteArray()
    private val hash = MessageDigest.getInstance("SHA-256").digest(bytes).hex()
    private val release = AndroidRelease("0.3.6-m5", 9, "测试更新", bytes.size.toLong(), hash)
    private val tag = "android-v0.3.6-m5"
    private val path = "download/$tag/"
    private val primary = PRIMARY + "latest/download/" + ANDROID_MANIFEST
    private val github = GITHUB + path + ANDROID_MANIFEST
    private val listing = """[
        {"tag_name":"v0.12.6"},
        {"tag_name":"android-v0.3.9","draft":true,"assets":[{"name":"SmartRemote-Android.json"}]},
        {"tag_name":"android-v0.3.8","assets":[{"name":"other.json"}]},
        {"tag_name":"android-v0.3.6-m5","prerelease":true,"assets":[
            {"name":"SmartRemote-Android.json","browser_download_url":"https://evil.invalid/fake"}]}
    ]""".toByteArray()

    private fun signed(edit: (JSONObject) -> Unit = {}): ByteArray {
        val data = JSONObject().put("format", "SmartRemote/android/1").put("version", release.version)
            .put("versionCode", release.versionCode).put("notes", release.notes)
            .put("apk", JSONObject().put("size", bytes.size).put("sha256", hash))
        edit(data)
        val payload = data.toString().toByteArray()
        val signature = Signature.getInstance("SHA256withRSA").run { initSign(keys.private); update(payload); sign() }
        val encode = Base64.getEncoder()
        return JSONObject().put("payload", encode.encodeToString(payload))
            .put("signature", encode.encodeToString(signature)).toString().toByteArray()
    }

    @Test fun productionKeyAndCrossPlatformSignature() {
        val production = releasePublicKey() as RSAPublicKey
        assertEquals(3072, production.modulus.bitLength())
        assertEquals(65537, production.publicExponent.toInt())
        assertEquals(release, androidRelease(signed(), keys.public, tag))
        assertTrue(release.newerThan(8))
        assertFalse(release.newerThan(9))
        assertFalse(release.newerThan(10))
        assertThrows(IllegalArgumentException::class.java) { androidRelease(signed(), production) }
        assertThrows(IllegalArgumentException::class.java) { androidRelease(signed(), keys.public, "android-v0.3.7") }
        // For a local release rehearsal, verify the PowerShell-produced manifest too.
        System.getenv("SR_TEST_ANDROID_MANIFEST")?.let { name ->
            val file = File(name)
            val actual = androidRelease(file.readBytes(), production)
            assertTrue(actual.verified(File(file.parentFile, actual.fileName)))
        }
    }

    @Test fun rejectUnsafeSignedFields() {
        for ((field, value) in listOf("format" to "SmartRemote/windows-x64/1", "version" to "../0.3.6",
            "version" to "0.3.6?token", "versionCode" to 0, "versionCode" to "9", "notes" to "a".repeat(2049))) {
            assertThrows(Exception::class.java) { androidRelease(signed { it.put(field, value) }, keys.public) }
        }
        for ((field, value) in listOf("size" to 0, "size" to 268435457, "sha256" to "ff")) {
            val invalid = signed { it.getJSONObject("apk").put(field, value) }
            assertThrows(IllegalArgumentException::class.java) { androidRelease(invalid, keys.public) }
        }
    }

    @Test fun primaryWorksWithoutGithub() {
        val manifest = signed()
        val requests = mutableListOf<String>()
        val feed = AndroidFeed({ url, send ->
            requests += url
            val response = if (url == primary) manifest else bytes
            send(response, response.size)
        }, keys.public)
        val file = folder.newFile()
        feed.download(feed.check(), file) {}
        assertEquals(listOf(primary, PRIMARY + path + release.fileName), requests)
        assertArrayEquals(bytes, file.readBytes())
    }

    @Test fun githubDiscoversPrereleaseAndPinsItsVersion() {
        val manifest = signed()
        val requests = mutableListOf<String>()
        val feed = AndroidFeed({ url, send ->
            requests += url
            when (url) {
                primary -> throw IOException()
                RELEASES -> send(listing, listing.size)
                github -> send(manifest, manifest.size)
                else -> fail("Unexpected request: $url")
            }
        }, keys.public)
        assertEquals(release, feed.check())
        assertEquals(listOf(primary, RELEASES, github), requests)
    }

    @Test fun githubRateLimitUsesRepositoryAtomIds() {
        val atom = """<feed><entry><id>tag:github.com,2008:Repository/1510915523/v0.12.5</id></entry>
            <entry><id>tag:github.com,2008:Repository/1510915523/android-v../fake</id></entry>
            <entry><id>tag:github.com,2008:Repository/1510915523/android-v0.3.6-m5</id></entry></feed>""".toByteArray()
        val manifest = signed()
        val feed = AndroidFeed({ url, send ->
            when (url) {
                primary, RELEASES -> throw IOException()
                RELEASE_ATOM -> send(atom, atom.size)
                github -> send(manifest, manifest.size)
                else -> fail("Unexpected request: $url")
            }
        }, keys.public)
        assertEquals(release, feed.check())
    }

    @Test fun badSignatureOrOversizeDoesNotRetry() {
        val broken = JSONObject(signed().decodeToString()).put("signature", Base64.getEncoder()
            .encodeToString(ByteArray(384))).toString().toByteArray()
        for (bad in listOf(broken, ByteArray(32769))) {
            val feed = AndroidFeed({ url, send ->
                assertEquals(primary, url)
                send(bad, bad.size)
            }, keys.public)
            assertThrows(Exception::class.java) { feed.check() }
        }
    }

    @Test fun brokenConnectionRestartsFileOnGithub() {
        val requests = mutableListOf<String>()
        val file = folder.newFile()
        val feed = AndroidFeed({ url, send ->
            requests += url
            if (url.startsWith(PRIMARY)) {
                send(ByteArray(5), 5)
                throw IOException()
            }
            send(bytes, bytes.size)
        }, keys.public)
        val progress = mutableListOf<Int>()
        feed.download(release, file) { progress += it }
        assertEquals(listOf(PRIMARY + path + release.fileName, GITHUB + path + release.fileName), requests)
        assertArrayEquals(bytes, file.readBytes())
        assertEquals(listOf(0, 45, 0, 100), progress)
        file.writeBytes(ByteArray(bytes.size))
        assertFalse(release.verified(file))
    }

    @Test fun rejectWrongHashSizeAndCancellationWithoutFallback() {
        val file = folder.newFile()
        for (n in bytes.size - 1..bytes.size + 1) {
            val feed = AndroidFeed({ url, send ->
                assertEquals(PRIMARY + path + release.fileName, url)
                send(ByteArray(n), n)
            }, keys.public)
            assertThrows(IllegalArgumentException::class.java) { feed.download(release, file) {} }
            assertFalse(file.exists())
        }
        var active = true
        val feed = AndroidFeed({ url, send ->
            assertEquals(PRIMARY + path + release.fileName, url)
            send(bytes, 1)
            active = false
            throw IOException()
        }, keys.public) { active }
        assertThrows(CancellationException::class.java) { feed.download(release, file) {} }
        assertFalse(file.exists())
    }

    @Test fun githubRedirectsUseOnlyHttpsReleaseAssets() {
        assertTrue(trustedAsset(URI("https://release-assets.githubusercontent.com/a?signature=value")))
        assertTrue(trustedAsset(URI("https://objects.githubusercontent.com:443/b")))
        for (bad in listOf("http://objects.githubusercontent.com/b", "https://objects.githubusercontent.com:80/b",
            "https://github.com@objects.githubusercontent.com/b", "https://objects.githubusercontent.com.example/b",
            "https://47.93.200.196/other", "file:///tmp/other")) assertFalse(trustedAsset(URI(bad)))
    }

    @Test fun livePrimaryChannelWithoutInstalling() {
        org.junit.Assume.assumeTrue(System.getenv("SR_TEST_ANDROID_LIVE") == "1")
        val feed = AndroidFeed({ url, receive ->
            assertTrue("Unexpected fallback: $url", url.startsWith(PRIMARY))
            fetchUpdate(url, receive)
        })
        val published = feed.check()
        val apk = folder.newFile()
        feed.download(published, apk) {}
        assertTrue(published.verified(apk))
        println("Verified primary " + published.fileName + " " + apk.length() + " bytes " + published.sha256)
    }

    // Old GitHub prereleases have an APK but no signed manifest. Exercise the APK fallback
    // independently, with the authentic manifest downloaded from the primary channel.
    @Test fun liveGithubApkFallbackWithPrimaryManifest() {
        org.junit.Assume.assumeTrue(System.getenv("SR_TEST_ANDROID_BACKUP") == "1")
        val requests = mutableListOf<String>()
        val feed = AndroidFeed({ url, receive ->
            requests += url
            when {
                url == primary -> fetchUpdate(url, receive)
                url.startsWith(PRIMARY) && url.endsWith(".apk") -> throw IOException("Simulate primary APK outage")
                url.startsWith(GITHUB) && url.endsWith(".apk") -> fetchUpdate(url, receive)
                else -> fail("Unexpected request: $url")
            }
        })
        val published = feed.check()
        val apk = folder.newFile()
        feed.download(published, apk) {}
        val asset = "download/android-v" + published.version + "/" + published.fileName
        assertEquals(listOf(primary, PRIMARY + asset, GITHUB + asset), requests)
        assertTrue(published.verified(apk))
        println("Verified GitHub APK against primary manifest: " + published.fileName +
            " " + apk.length() + " bytes " + published.sha256)
    }

    @Test fun liveGithubManifestAndApkWithoutPrimary() {
        org.junit.Assume.assumeTrue(System.getenv("SR_TEST_ANDROID_GITHUB") == "1")
        val requests = mutableListOf<String>()
        val feed = AndroidFeed({ url, receive ->
            requests += url
            if (url.startsWith(PRIMARY)) throw IOException("Simulate primary channel outage")
            assertTrue("Unexpected request: $url", url == RELEASES || url == RELEASE_ATOM || url.startsWith(GITHUB))
            fetchUpdate(url, receive)
        })
        val published = feed.check()
        val apk = folder.newFile()
        feed.download(published, apk) {}
        val prefix = "download/android-v" + published.version + "/"
        val discovery = if (RELEASE_ATOM in requests) listOf(RELEASES, RELEASE_ATOM) else listOf(RELEASES)
        assertEquals(listOf(primary) + discovery + listOf(GITHUB + prefix + ANDROID_MANIFEST,
            PRIMARY + prefix + published.fileName, GITHUB + prefix + published.fileName), requests)
        assertTrue(published.verified(apk))
        println("Verified GitHub manifest and APK using " + discovery.last() + ": " +
            published.fileName + " " + apk.length() + " bytes " + published.sha256)
    }
}
