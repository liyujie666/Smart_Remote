package com.smartremote.lan

import org.junit.Assert.*
import org.junit.Test

class KeyboardInputTest {
    private val events = mutableListOf<String>()
    private var accepted = true
    private val input = RemoteInput({ _, action, code, _, _, _ -> events.add("$action:$code") },
        38, true, DesktopSurface()) { _, line -> accepted && events.add("text:$line") }
    private val phone = PhoneTyping(input) {}

    init {
        input.beforeKey = phone::beforeKey
    }

    @Test fun pinyinStaysLocalUntilCandidateAndEnterIsAlwaysSeparate() {
        phone.stage("yi")
        phone.stage("yi'wan'cheng")
        input.keyTap(13)
        input.chord(listOf(Shift, 13))
        phone.enter()
        assertTrue(events.isEmpty())
        phone.commit("已完成")
        phone.finish()
        assertEquals(listOf("text:已完成"), events)
        phone.enter()
        assertEquals(listOf("text:已完成", "5:13", "6:13"), events)
    }

    @Test fun imeFinishingAnEnglishWordOrRepeatingOneCharacterDoesNotDropText() {
        phone.stage("test")
        phone.finish()
        phone.finish()
        phone.commit(" ")
        phone.commit("好")
        phone.commit("好")
        phone.commit("\n")
        assertEquals(listOf("text:test", "text: ", "text:好", "text:好", "5:13", "6:13"), events)
    }

    @Test fun candidateReplacesPendingFinishButAnEnglishSpacePreservesTheWord() {
        phone.stage("nihao")
        phone.requestFinish()
        phone.commit("你好")
        phone.finish()
        phone.stage("Hello")
        phone.requestFinish()
        phone.commit(" ")
        phone.finish()
        assertEquals(listOf("text:你好", "text:Hello", "text: "), events)
    }

    @Test fun finishingAndEnterWithinOneImeBatchSubmitInOrderExactlyOnce() {
        phone.stage("Hello")
        phone.requestFinish()
        phone.commit("\n")
        phone.finish()
        phone.stage("World")
        phone.requestFinish()
        phone.enter()
        phone.finish()
        assertEquals(listOf("text:Hello", "5:13", "6:13", "text:World", "5:13", "6:13"), events)
    }

    @Test fun localDeletionAndEmptyCompositionDoNotEraseTheDesktop() {
        phone.stage("拼😀")
        phone.erase(1, 0)
        assertEquals("拼", phone.composing)
        phone.commit("")
        phone.finish()
        phone.erase(Int.MAX_VALUE, Int.MAX_VALUE)
        assertTrue(events.isEmpty())
        phone.erase(1, 0)
        phone.erase(0, 1)
        assertEquals(listOf("5:8", "6:8", "5:46", "6:46"), events)
    }

    @Test fun submitFailureStopsEnterAndDoesNotRetryBehindTheUsersBack() {
        accepted = false
        phone.commit("已完成")
        phone.enter()
        input.keyTap(13)
        phone.commit("\r\n")
        assertTrue(events.isEmpty())
        assertTrue(phone.retryable)
        accepted = true
        phone.retry()
        assertFalse(phone.failed)
        assertEquals(listOf("text:已完成"), events)
        phone.enter(true)
        assertEquals(listOf("text:已完成", "5:16", "5:13", "6:13", "6:16"), events)
    }

    @Test fun multilinePasteAndRetiredImeCannotSubmitAnOldMessage() {
        phone.commit("不要\n发送")
        assertTrue(phone.failed)
        phone.enter()
        phone.discard()
        phone.stage("draft")
        input.retire()
        phone.finish()
        phone.commit("late")
        phone.enter()
        assertTrue(events.isEmpty())
    }

    @Test fun commonCtrlKeyCanCombineWithPhoneLetter() {
        input.keyTap(Ctrl)
        phone.commit("s")
        assertEquals(listOf("5:17", "5:83", "6:83", "6:17"), events)
        assertFalse(input.active(Ctrl))
    }

    @Test fun printableUsKeysUseCorrectWindowsVirtualKeys() {
        val keys = computerRows(false).flatten().map { it.vk }
        for (char in ' '..'~') {
            val chord = symbolKey(char)
            assertTrue("$char", chord.isNotEmpty() && keys.containsAll(chord))
        }
        assertEquals(listOf(Shift, 49), symbolKey('!'))
        assertEquals(listOf(Shift, 0xDE), symbolKey('"'))
        assertEquals(listOf(0xDC), symbolKey('\\'))
        assertEquals(listOf(0xBF), symbolKey('/'))
        assertEquals(listOf(65), symbolKey('a'))
        assertEquals(listOf(Shift, 65), symbolKey('A'))
        assertTrue(symbolKey('中').isEmpty())
    }
}
