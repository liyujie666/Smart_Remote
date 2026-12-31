plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.plugin.compose")
}

val nativeRoot = rootProject.file("../..")
// Build both clients from the same public release key (Windows BCRYPT_RSAPUBLIC_BLOB).
val updateKey = Regex("""UpdatePublicKey\[\]\s*=\s*"([A-Za-z0-9+/=]+)";""")
    .find(nativeRoot.resolve("src/updatekey.h").readText())?.groupValues?.get(1)
    ?: error("Missing release public key in src/updatekey.h")
val openssl = providers.gradleProperty("srOpenSslDir")
    .getOrElse(nativeRoot.resolve("build-m2/openssl").absolutePath)

android {
    namespace = "com.smartremote.lan"
    compileSdk { version = release(37) }
    ndkVersion = "30.0.16248370"
    providers.gradleProperty("srNdkPath").orNull?.let { ndkPath = it }
    defaultConfig {
        applicationId = "com.smartremote.lan"
        minSdk = 26
        targetSdk = 37
        versionCode = 13
        versionName = "0.3.10-m5"
        buildConfigField("String", "UPDATE_KEY", "\"$updateKey\"")
        ndk { abiFilters += listOf("arm64-v8a", "x86_64") }
        externalNativeBuild.cmake {
            arguments += listOf("-DSR_PRODUCT=viewer", "-DBUILD_TESTING=OFF",
                "-DSR_OPENSSL_DIR=${file(openssl).invariantSeparatorsPath}", "-DANDROID_STL=c++_static")
            targets += "smartremote"
        }
    }
    externalNativeBuild.cmake {
        path = nativeRoot.resolve("CMakeLists.txt")
        version = providers.gradleProperty("srCmakeVersion").getOrElse("3.22.1")
    }
    buildFeatures {
        compose = true
        buildConfig = true
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    buildTypes {
        release {
            // The static JNI entry points and callback names must be preserved.
            optimization { enable = false }
        }
    }
}

dependencies {
    implementation(platform("androidx.compose:compose-bom:2026.02.01"))
    implementation("androidx.activity:activity-compose:1.8.0")
    implementation("androidx.core:core-ktx:1.10.1")
    implementation("androidx.lifecycle:lifecycle-runtime-ktx:2.6.1")
    implementation("androidx.lifecycle:lifecycle-viewmodel:2.6.1")
    implementation("androidx.compose.material3:material3")
    implementation("androidx.compose.ui:ui")
    implementation("androidx.compose.ui:ui-graphics")
    testImplementation("junit:junit:4.13.2")
    // The Android SDK stub has no JSON parser in local JVM tests.
    testImplementation("org.json:json:20250517")
}
