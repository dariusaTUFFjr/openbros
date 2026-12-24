import java.io.File

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
    id("org.jetbrains.kotlin.plugin.compose")
}

fun detectSdkSubdir(subdir: String): String? {
    val sdkRoot = System.getenv("ANDROID_HOME")
        ?: System.getenv("ANDROID_SDK_ROOT")
        ?: return null
    val dir = File(sdkRoot, subdir)
    if (!dir.isDirectory) return null
    return dir.listFiles()?.filter { it.isDirectory }?.map { it.name }?.maxOrNull()
}

val resolvedNdkVersion = providers.gradleProperty("openbros.ndkVersion").orNull
    ?: detectSdkSubdir("ndk")
val resolvedCmakeVersion = providers.gradleProperty("openbros.cmakeVersion").orNull
    ?: detectSdkSubdir("cmake")

android {
    namespace = "org.openbros.android"
    compileSdk = 35
    if (resolvedNdkVersion != null) {
        ndkVersion = resolvedNdkVersion
    }

    defaultConfig {
        applicationId = "org.openbros.android"
        minSdk = 29 // Android 10+ ARM64
        targetSdk = 35
        versionCode = 2
        versionName = "0.2.0-beta"
        manifestPlaceholders["appLabel"] = "OpenBros"

        ndk {
            abiFilters += listOf("arm64-v8a")
        }

        externalNativeBuild {
            cmake {
                targets += listOf("openbros_jni")
                arguments += listOf(
                    // Also for debug builds: unoptimised, the engine is several times slower.
                    "-DCMAKE_BUILD_TYPE=RelWithDebInfo",
                    "-DANDROID_STL=c++_static",
                    "-DANDROID_PLATFORM=android-29",
                    "-DOPENBROS_BUILD_ANDROID_JNI=ON",
                    "-DOPENBROS_BUILD_TESTS=OFF",
                    "-DOPENBROS_BUILD_HEADER_CHECKS=OFF"
                )
            }
        }
    }

    signingConfigs {
        // Not a secret, on purpose. With the key each machine makes up for itself, a test build could
        // not be installed over an earlier one from somewhere else. Release builds never use it.
        getByName("debug") {
            storeFile = file("debug.keystore")
            storeType = "pkcs12"
            storePassword = "android"
            keyAlias = "androiddebugkey"
            keyPassword = "android"
        }
        create("release") {
            val ksPath = System.getenv("OPENBROS_KEYSTORE_PATH")
            if (!ksPath.isNullOrBlank() && File(ksPath).isFile) {
                storeFile = File(ksPath)
                storePassword = System.getenv("OPENBROS_KEYSTORE_PASSWORD")
                keyAlias = System.getenv("OPENBROS_KEY_ALIAS")
                keyPassword = System.getenv("OPENBROS_KEY_PASSWORD")
            }
        }
    }

    buildTypes {
        debug {
            isMinifyEnabled = false
            // Installs next to a release build instead of clashing with its signature.
            applicationIdSuffix = ".debug"
            manifestPlaceholders["appLabel"] = "OpenBros Beta"
        }
        release {
            isMinifyEnabled = false
            val ksPath = System.getenv("OPENBROS_KEYSTORE_PATH")
            // Without a keystore the release APK stays unsigned. The debug key would be a trap: a later
            // properly signed version could not be installed over it.
            if (!ksPath.isNullOrBlank() && File(ksPath).isFile) {
                signingConfig = signingConfigs.getByName("release")
            }
        }
    }

    externalNativeBuild {
        cmake {
            path = file("../../CMakeLists.txt")
            if (resolvedCmakeVersion != null) {
                version = resolvedCmakeVersion
            }
        }
    }

    sourceSets {
        getByName("main") {
            java.srcDirs("src/main/java", "src/main/kotlin", "../recomp/src/main/java")
            // The licences go with the app: it is what people get.
            assets.srcDir(layout.buildDirectory.dir("generated/licences"))
        }
        getByName("test") {
            java.srcDirs("src/test/kotlin")
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    kotlinOptions {
        jvmTarget = "17"
    }

    testOptions {
        // `Log` and the like do nothing in the tests, which run on the computer.
        unitTests.isReturnDefaultValues = true
    }

    packaging {
        // Unpacked at installation: the translator is a program, and Android starts none from inside the APK.
        jniLibs.useLegacyPackaging = true
    }

    buildFeatures {
        compose = true
        buildConfig = true
    }
}

val copyLicences by tasks.registering(Copy::class) {
    from("../../LICENSE", "../../THIRD_PARTY_NOTICES.md", "../../licences")
    into(layout.buildDirectory.dir("generated/licences/licences"))
}
tasks.named("preBuild") { dependsOn(copyLicences) }

dependencies {
    val composeBom = platform("androidx.compose:compose-bom:2024.10.01")
    implementation(composeBom)
    implementation("androidx.activity:activity-compose:1.9.3")
    implementation("androidx.compose.material3:material3")
    implementation("androidx.compose.ui:ui")
    implementation("androidx.compose.foundation:foundation")
    implementation("androidx.documentfile:documentfile:1.0.1")
    implementation("androidx.webkit:webkit:1.12.1")
    testImplementation("junit:junit:4.13.2")
    testImplementation("org.json:json:20240303") // Android's own is empty outside a phone
}
