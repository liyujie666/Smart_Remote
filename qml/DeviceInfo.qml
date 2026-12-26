import QtQuick

QtObject {
    required property var device
    readonly property string platform: device && device.platform || ""
    readonly property string kind: device && device.deviceType || (platform === "windows" ? "computer" : "")
    readonly property string label: kind === "phone" ? "手机" : kind === "tablet" ? "平板" :
                                    kind === "computer" ? "电脑" : ""
    readonly property string icon: kind === "phone" ? "phone" : kind === "tablet" ? "tablet" :
                                   kind === "computer" ? "monitor" : "devices"
    readonly property string system: device && device.system ||
        (platform === "windows" ? "Windows" : platform === "android" ? "Android" :
         platform === "ios" ? "iOS" : platform === "harmonyos" ? "HarmonyOS" : platform)
    readonly property string brand: device && device.brand || ""
    readonly property string model: device && device.model || ""
    readonly property string number: device && device.number || ""
    readonly property string displayNumber: number.replace(/^(\d{3})(\d{3})(\d{3})$/, "$1 $2 $3")
}
