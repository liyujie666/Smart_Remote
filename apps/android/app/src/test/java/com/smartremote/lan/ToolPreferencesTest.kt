package com.smartremote.lan

import org.junit.Assert.*
import org.junit.Test

class ToolPreferencesTest {
    private val keys = commonKeyGroups.flatMap { it.second }
    private fun key(label: String) = keys.single { it.label == label }

    @Test fun defaultsMatchTheApprovedRailsAndFourKeys() {
        val controls = ToolLayout()
        assertEquals(listOf("常用键", "粘贴", "撤销", "保存"), controls.side(true).map { it.label })
        assertEquals(listOf("键盘", "复制", "换行", "Esc"), controls.side(false).map { it.label })
        assertEquals(listOf("Tab", "回车", "Ctrl", "Shift"), controls.favorites.map { it.label })
        assertEquals(listOf(Ctrl, 83), ToolAction.Save.keys)
        assertEquals(listOf(Shift, 13), ToolAction.NewLine.keys)
        assertEquals(listOf(9, 13, Ctrl, Shift), controls.favorites.flatMap { it.codes })
    }

    @Test fun movingBetweenRailsAndReplacingAUsedActionNeverDuplicatesIt() {
        val controls = ToolLayout().assign(0, ToolAction.Copy)
        assertEquals(ToolAction.Copy, controls.rails[0])
        assertEquals(ToolAction.Common, controls.rails[6])
        val moved = controls.swap(0, 9).assign(2, null).compact()
        assertEquals(listOf(ToolAction.Paste, ToolAction.Save), moved.side(true))
        assertEquals(ToolAction.Copy, moved.side(false).last())
        assertEquals(1, moved.rails.count { it == ToolAction.Copy })
        val refilled = moved.assign(2, ToolAction.SelectAll)
        assertEquals(ToolAction.SelectAll, refilled.side(true).last())
        assertEquals(refilled, ToolLayout.decode(refilled.encode()))
    }

    @Test fun supportsReorderingAndSwappingAndEnforcesKeyLimits() {
        val defaults = ToolLayout()
        val reordered = defaults.moveKey(1, 7)
        assertEquals(listOf("Tab", "Ctrl", "Shift", "回车"), reordered.favorites.map { it.label })
        val changed = reordered.editKey(key("回车"), 0)
        assertEquals(listOf("回车", "Ctrl", "Shift", "Tab"), changed.favorites.map { it.label })
        val single = defaults.editKey(key("Tab")).editKey(key("回车")).editKey(key("Ctrl"))
        assertEquals(single, single.editKey(key("Shift")))
        val full = defaults.editKey(key("A")).editKey(key("F2")).editKey(key("Del")).editKey(key("←"))
        assertEquals(8, full.favorites.size)
        assertEquals(full, full.editKey(key("F12")))
        assertEquals(key("F12"), full.editKey(key("F12"), 6).favorites[6])
    }

    @Test fun eachCatalogKeyHasAUniquePersistableWindowsMapping() {
        assertEquals(keys.size, keys.distinctBy { it.id }.size)
        assertEquals(listOf(Shift, 49), key("!").codes)
        assertEquals(listOf(113), key("F2").codes)
        assertEquals(listOf(65), key("A").codes)
        for (item in keys) {
            assertTrue(item.codes.isNotEmpty())
            assertTrue(item.codes.all { it in 8..254 })
            val one = ToolLayout(favorites = listOf(item))
            assertEquals(one, ToolLayout.decode(one.encode()))
        }
    }

    @Test fun persistsOnExplicitCompletionOnlyAndIgnoresBadSavedLayouts() {
        var stored: String? = null
        val settings = ToolPreferences(stored) { stored = it }
        val draft = settings.layout.swap(3, 6).assign(1, null).editKey(key("F2"))
        assertNull(stored)
        settings.applyLayout(draft)
        val reopened = ToolPreferences(stored) { fail("Reopening must not rewrite settings") }
        assertEquals(draft.compact(), reopened.layout)
        val valid = ToolLayout().encode()
        for (bad in listOf("", "bad", valid.replace("Paste", "Copy"), valid.replace("Save", "Unknown"),
            valid.substringBefore('|') + "|9,9", valid.substringBefore('|') + "|255",
            valid.substringBefore('|') + "|13,9,16,17,18,19,20,27,32")) {
            assertEquals(ToolLayout(), ToolLayout.decode(bad))
        }
    }
}
