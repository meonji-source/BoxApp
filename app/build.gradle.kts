plugins { id("com.android.application"); id("org.jetbrains.kotlin.android") }
android {
    namespace = "dev.box"
    compileSdk = 34
    ndkVersion = "26.1.10909125"
    defaultConfig {
        applicationId = "dev.box"; minSdk = 26; targetSdk = 28; versionCode = 1; versionName = "0.1"
        ndk { abiFilters += "arm64-v8a" }
    }
    // Same key on every build, so a new APK installs over the old one and keeps the app's data.
    // It is a debug key for personal builds; do not use it for a public release.
    signingConfigs {
        getByName("debug") {
            storeFile = file("box-debug.keystore"); storePassword = "android"
            keyAlias = "androiddebugkey"; keyPassword = "android"
        }
    }
    externalNativeBuild { cmake { path = file("src/main/cpp/CMakeLists.txt"); version = "3.22.1" } }
    packaging { jniLibs { useLegacyPackaging = true; keepDebugSymbols += listOf("**/libproot.so", "**/libbench.so", "**/libgputest_*.so") } }
    compileOptions { sourceCompatibility = JavaVersion.VERSION_17; targetCompatibility = JavaVersion.VERSION_17 }
    kotlinOptions { jvmTarget = "17" }
}
dependencies {
    implementation("org.apache.commons:commons-compress:1.26.2")
    implementation("org.tukaani:xz:1.9")
}
