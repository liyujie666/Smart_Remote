package com.smartremote.lan

import org.junit.Assert.assertEquals
import org.junit.Test

class SystemLabelTest {
    @Test fun windowsUsesProductVersionOnly() {
        assertEquals("Windows 10", compactSystemLabel("Windows 10 Version 22H2", "windows"))
        assertEquals("Windows 10", compactSystemLabel("window 10 version 22h2", ""))
        assertEquals("Windows 11", compactSystemLabel("Microsoft Windows 11 Pro (Build 26100)", "win32"))
        assertEquals("Windows 11", compactSystemLabel("Win11 24H2", ""))
        assertEquals("Windows 8.1", compactSystemLabel("Windows 8.1 Pro", "win"))
        assertEquals("Windows Server 2022", compactSystemLabel("Windows Server 2022 Standard", "windows"))
    }

    @Test fun mobileAndDesktopLabelsOmitBuildsAndPatchLevels() {
        assertEquals("Android 14", compactSystemLabel("Android 14 (API 34)", "android"))
        assertEquals("Android 15", compactSystemLabel("15.0.2", "android"))
        assertEquals("iOS 18", compactSystemLabel("iOS 18.2.1", "ios"))
        assertEquals("macOS 15", compactSystemLabel("macOS 15.3 Sequoia", "macos"))
        assertEquals("HarmonyOS 4", compactSystemLabel("HarmonyOS 4.2.0", "harmonyos"))
        assertEquals("Ubuntu 24.04", compactSystemLabel("Ubuntu 24.04.1 LTS", "linux"))
    }

    @Test fun missingVersionsPreserveFamilyWithoutInferringFromUpdateCodes() {
        assertEquals("Windows", compactSystemLabel("Windows Version 22H2", "win"))
        assertEquals("Windows", compactSystemLabel("", "win32"))
        assertEquals("Android", compactSystemLabel("", "android"))
        assertEquals("", compactSystemLabel("", ""))
        val device = AccountDevice("a", "Office", true, false, true, "windows", system = "Windows 11 Version 24H2")
        assertEquals("Windows 11 Version 24H2", device.systemLabel)
    }
}
