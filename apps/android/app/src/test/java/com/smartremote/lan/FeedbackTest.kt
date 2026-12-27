package com.smartremote.lan

import org.junit.Assert.*
import org.junit.Test

class FeedbackTest {
    private val feedback = Feedback().apply { connect("hub", "test", "phone", true) }

    @Test fun onlyMatchingReceiptMarksDelivery() {
        feedback.edit("  中文\n🙂  ", FeedbackType.Suggestion)
        val item = checkNotNull(feedback.begin())
        assertEquals("suggestion", item.kind.wire)
        assertEquals("中文\n🙂", item.text)
        assertTrue(item.id.matches(Regex("[a-f0-9]{32}")))
        assertNull(feedback.begin())
        assertFalse(feedback.result("unrelated", true, ""))
        assertTrue(feedback.pending)
        assertTrue(feedback.records.isEmpty())
        assertTrue(feedback.result(item.id, true, ""))
        assertFalse(feedback.result(item.id, true, ""))
        assertEquals(listOf(item), feedback.records.toList())
        assertEquals("", feedback.draft)
    }

    @Test fun uncertainDeliveryRetainsDraftAndReusesId() {
        feedback.edit("hello")
        val item = checkNotNull(feedback.begin())
        feedback.timeout()
        assertFalse(feedback.pending)
        assertEquals(item, feedback.begin())
        feedback.disconnect()
        assertTrue(feedback.records.isEmpty())
        assertEquals("hello", feedback.draft)
        assertNull(feedback.begin())
        feedback.connect("hub", "test", "phone", true)
        assertEquals(item, feedback.begin())
        assertTrue(feedback.result(item.id, false, "写入失败"))
        assertEquals("写入失败", feedback.status)
        assertTrue(feedback.records.isEmpty())
        feedback.edit("other")
        val newer = checkNotNull(feedback.begin())
        assertNotEquals(item.id, newer.id)
        assertFalse(feedback.result(item.id, true, ""))
        assertEquals("other", feedback.draft)
        assertTrue(feedback.pending)
    }

    @Test fun lateReceiptNeverOverwritesNewEdits() {
        feedback.edit("first")
        val item = checkNotNull(feedback.begin())
        feedback.timeout()
        feedback.edit("second")
        assertTrue(feedback.result(item.id, true, ""))
        assertEquals("second", feedback.draft)
        assertEquals(listOf(item), feedback.records.toList())
    }

    @Test fun unsupportedHubAndAccountBoundary() {
        feedback.edit("  ")
        assertNull(feedback.begin())
        feedback.edit("x".repeat(501))
        assertNull(feedback.begin())
        feedback.edit("private")
        feedback.connect("hub", "test", "phone", false)
        assertNull(feedback.begin())
        assertEquals("private", feedback.draft)
        feedback.connect("other", "test", "phone", true)
        assertEquals("", feedback.draft)
        feedback.edit("another")
        val item = checkNotNull(feedback.begin())
        feedback.connect("other", "user2", "phone", true)
        assertFalse(feedback.result(item.id, true, ""))
        assertTrue(feedback.records.isEmpty())
        assertEquals("", feedback.draft)
    }
}
