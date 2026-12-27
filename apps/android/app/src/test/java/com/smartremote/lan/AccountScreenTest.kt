package com.smartremote.lan

import org.junit.Assert.*
import org.junit.Test

class AccountScreenTest {
    @Test fun directoriesExcludeLocalAndDoNotOfferBusyOfflineOrViewerDevices() {
        fun pc(id: String, online: Boolean = true, busy: Boolean = false, host: Boolean = true) =
            AccountDevice(id, id, online, busy, host, if (host) "windows" else "android")
        val devices = listOf(pc("me", host = false), pc("tablet", host = false), pc("office"),
            pc("busy", busy = true), pc("laptop", online = false), pc("home"))
        val visible = visibleDevices(devices, "me")
        assertEquals(listOf("home", "office", "busy", "laptop", "tablet"), visible.map { it.id })
        assertEquals(2, visible.count { it.availability == Availability.Ready })
        assertEquals(Availability.Controller, visible.last().availability)
        assertEquals(Availability.Offline, pc("stale", online = false, busy = true).availability)
        assertEquals(Availability.Busy, pc("busy", busy = true).availability)
    }

    @Test fun pinDoesNotJumpAcrossAvailabilityAndNamesDoNotCollapseIdentities() {
        val pc = AccountDevice("a", "办公室", true, false, true, "windows")
        val second = pc.copy(id = "b")
        val offline = pc.copy(id = "c", online = false)
        val list = listOf(pc, second, offline)
        assertEquals(listOf("b", "a", "c"), visibleDevices(list, "me", "b").map { it.id })
        assertEquals(listOf("a", "b", "c"), visibleDevices(list, "me", "c").map { it.id })
    }

    @Test fun metadataIsIndependentOfNameAndHostRights() {
        val old = AccountDevice("a", "ALP-AN00", false, false, true, "")
        assertEquals("", old.typeLabel)
        assertEquals("", old.systemLabel)
        assertEquals(Symbol.Devices, old.typeIcon)
        val phone = old.copy(canHost = false, platform = "android", deviceType = "phone",
            brand = "荣耀", model = "X50", system = "Android 14")
        assertEquals("手机", phone.typeLabel)
        assertEquals("Android 14", phone.systemLabel)
        assertEquals("荣耀 X50", phone.productLabel)
        assertEquals("荣耀 X50", phone.copy(model = "荣耀 X50").productLabel)
        assertEquals(Availability.Offline, phone.availability)
        assertEquals(Availability.Controller, phone.copy(online = true).availability)
        assertEquals(Symbol.Tablet, phone.copy(deviceType = "tablet").typeIcon)
        assertEquals(Symbol.PC, old.copy(platform = "windows", canHost = false).typeIcon)
    }

    @Test fun feedbackKeepsDraftAndRecordsOnlyCompleteEntriesNewestFirst() {
        val feedback = Feedback()
        feedback.connect("hub", "guest", "phone", true)
        feedback.edit("  ")
        assertNull(feedback.begin())
        feedback.edit("a".repeat(501))
        assertNull(feedback.begin())
        assertTrue(feedback.records.isEmpty())
        feedback.edit("a".repeat(500), FeedbackType.Suggestion)
        feedback.result(checkNotNull(feedback.begin()).id, true, "")
        assertEquals(FeedbackType.Issue, feedback.kind)
        assertEquals("", feedback.draft)
        feedback.edit("  问题  ")
        feedback.result(checkNotNull(feedback.begin()).id, true, "")
        assertEquals(listOf(FeedbackType.Issue to "问题", FeedbackType.Suggestion to "a".repeat(500)),
            feedback.records.map { it.kind to it.text })
        assertTrue(Feedback().records.isEmpty())
    }

    @Test fun rejectOwnNumberLeadingZeroAndIncompleteAssistance() {
        val own = "123456789"
        for (bad in listOf(own, "000123456", "12345678", "1234567890", "12a456789", "１２３４５６７８９"))
            assertNotNull(assistanceProblem(bad, own))
        assertNull(assistanceProblem("912345678", own))
    }

    @Test fun groupingKeepsImeCursorInBounds() {
        val digits = "123456789"
        assertEquals("123 456 789", groupedNumber(digits))
        for (length in 0..digits.length) {
            val display = groupedNumber(digits.take(length))
            for (i in 0..length) {
                val position = NumberGroups.originalToTransformed(i)
                assertTrue(position in 0..display.length)
                assertEquals(i, NumberGroups.transformedToOriginal(position))
            }
            for (position in 0..display.length)
                assertTrue(NumberGroups.transformedToOriginal(position) in 0..length)
        }
    }

    @Test fun signInNicknamesAreScopedToAccountAndDirectory() {
        val pin = "ab".repeat(32)
        val profile = AccountState(user = "alex", name = "私人平板", pin = pin)
        assertEquals("私人平板", signInName(profile, "Alex ", pin.uppercase(), "Android"))
        assertEquals("Android", signInName(profile, "bob", pin, "Android"))
        assertEquals("Android", signInName(profile, "alex", "ac".repeat(32), "Android"))
    }

    @Test fun signInMatchesDesktopFieldLengths() {
        val password = "0123456789"
        assertNull(signInProblem(" AbC.D-E_8 ", password, "我的手机"))
        assertNotNull(signInProblem("ab", password, "手机"))
        assertNotNull(signInProblem("a".repeat(33), password, "手机"))
        assertNotNull(signInProblem("abc", password.dropLast(1), "手机"))
        assertNotNull(signInProblem("abc", " ".repeat(10), "手机"))
        assertNotNull(signInProblem("abc", "a".repeat(129), "手机"))
        assertNotNull(signInProblem("abc", password, "无效<名称"))
        assertNotNull(signInProblem("abc", password, "A".repeat(49)))
    }

    @Test fun customServerValidatesEndpointAndFullFingerprint() {
        val pin = "AB".repeat(32)
        val spaced = pin.chunked(2).joinToString(": ")
        assertEquals(pin.lowercase(), compactPin(spaced))
        assertNull(serverProblem("192.168.1.8:45875", spaced))
        assertNotNull(serverProblem("192.168.1.8:65536", pin))
        assertNotNull(serverProblem("192.168.1.8:45875", pin.dropLast(1)))
        assertNotNull(serverProblem("192.168.1.8:45875", pin.replace('A', 'X')))
    }
}
