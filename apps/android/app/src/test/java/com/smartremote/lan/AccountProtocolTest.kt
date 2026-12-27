package com.smartremote.lan

import org.junit.Assert.*
import org.junit.Test

class AccountProtocolTest {
    @Test fun directoryLocatorIsStableButScoped() {
        val id = "abc0123412345678"
        val key = deviceLocator(DefaultHub.PIN, "li", id)
        assertTrue(validHex.matches(checkNotNull(key)))
        assertEquals(key, deviceLocator(DefaultHub.PIN, "li", id.uppercase()))
        assertNotEquals(key, deviceLocator(DefaultHub.PIN, "li", "abc0123412345679"))
        assertNotEquals(key, deviceLocator(DefaultHub.PIN, "other", id))
        assertNotEquals(key, deviceLocator("ab".repeat(32), "li", id))
        for (broken in listOf(null, "", "0", "0000000000000000", "9774d56d682e549c", "not-an-id"))
            assertNull(deviceLocator(DefaultHub.PIN, "li", broken))
    }

    @Test fun factoryModelIsNotGuessedFromAnAlias() {
        val brand = androidBrand("HONOR", "")
        assertEquals("荣耀 X50", androidName(brand, androidModel(brand, "ALI-AN00")))
        assertEquals("荣耀 ALP-AN00", androidName(brand, androidModel(brand, "ALP-AN00")))
        assertEquals("ALI-AN00", androidModel("other", "ALI-AN00"))
        assertEquals("Pixel 9", androidName("Pixel", "Pixel 9"))
    }

    @Test fun onlyAcceptBoundedJpegMatchingDirectoryTag() {
        val jpeg = byteArrayOf(-1, -40, 1, 2, -1, -39)
        val encoded = java.util.Base64.getEncoder().encodeToString(jpeg)
        val tag = java.security.MessageDigest.getInstance("SHA-256").digest(jpeg).hex()
        assertArrayEquals(jpeg, checkedCover(encoded, tag))
        assertNull(checkedCover(encoded, "00".repeat(32)))
        assertNull(checkedCover("!".repeat(8), tag))
        assertNull(checkedCover("A".repeat(54620), tag))
    }

    @Test fun matchingNetworksOnly() {
        val links = listOf(Subnet("192.168.10.10", 24), Subnet("10.0.2.16", 24))
        val list = listOf("192.168.10.10", "127.0.0.1", "203.0.113.1", "172.28.8.10",
            "10.0.2.2", "192.168.10.30", "192.168.10.30", "10.0.2.256", "10.00.2.12")
        assertEquals(listOf("10.0.2.2", "192.168.10.30"),
            candidates("203.0.113.1", "172.28.8.10", list, links))
        assertEquals(listOf("172.28.8.10", "10.0.2.2", "192.168.10.30"),
            candidates("10.8.0.1", "172.28.8.10", list, links))
        assertTrue(candidates("10.8.0.1", "203.0.113.1", list, emptyList()).isEmpty())
        assertFalse(Subnet("10.2.2.4", 0).accepts("10.2.3.4"))
    }

    @Test fun serverAndIdentifiers() {
        assertEquals("hub.example:45875", endpoint(" Hub.Example "))
        assertEquals("192.168.1.1:443", endpoint("192.168.1.1:443"))
        for (address in listOf("https://hub", "127.0.0.1:0", "host:65536", "10.1", "u@hub", "a:b:c"))
            assertNull(endpoint(address))
        assertEquals(DefaultHub.PIN, DefaultHub.PIN.bytes32().hex())
        assertFalse(deviceNumber.matches("012345678"))
        assertFalse(validName("Phone\n"))
        assertTrue(validName("我的手机"))
    }

    @Test fun desktopKeyBindsBothRolesAndCall() {
        val shared = ByteArray(32) { it.toByte() }
        val salt = "42".repeat(32).bytes32()
        val sid = "10".repeat(32)
        val host = "ab".repeat(32)
        val viewer = "cd".repeat(32)
        val key = desktopKey(shared, salt, sid, host, viewer).hex()
        assertEquals("7b3d05204d521f624d4d5229ed96bc680d03c9cd266997de4a64d72ca89083a8", key)
        assertNotEquals(key, desktopKey(shared, salt, sid, viewer, host).hex())
        assertNotEquals(key, desktopKey(shared, salt, "01".repeat(32), host, viewer).hex())
        assertTrue(runCatching { desktopKey(ByteArray(32), salt, sid, host, viewer) }.isFailure)
    }
}
