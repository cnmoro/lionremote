plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
    id("org.jetbrains.kotlin.plugin.compose")
}

// The version is the one of everything else
val lionVersion = Regex("set\\(VERSION ([0-9.]+)\\)")
    .find(rootDir.resolve("../CMakeLists.txt").readText())!!.groupValues[1]

// Made by lion/deps/android.sh
val nativeDeps = (findProperty("nativeDeps") ?: System.getenv("LIONREMOTE_ANDROID_DEPS")
    ?: rootDir.resolve("../build/android-deps").path).toString()

val keystore = System.getenv("LIONREMOTE_KEYSTORE")

android {
    namespace = "io.github.cnmoro.lionremote"
    compileSdk = 35
    ndkVersion = "27.2.12479018"

    defaultConfig {
        applicationId = "io.github.cnmoro.lionremote"
        minSdk = 29
        targetSdk = 35
        versionName = lionVersion
        versionCode = lionVersion.split(".").map { it.toInt() }
            .let { it[0] * 10000 + it[1] * 100 + it[2] }
        testInstrumentationRunner = "androidx.test.runner.AndroidJUnitRunner"
        ndk { abiFilters += "arm64-v8a" }
        externalNativeBuild {
            cmake {
                arguments += listOf("-DANDROID_STL=c++_static", "-DANDROID_DEPS=$nativeDeps",
                                    "-DCMAKE_BUILD_TYPE=Release")
                targets += "lionremote"
            }
        }
    }

    signingConfigs {
        if (keystore != null) {
            create("release") {
                storeFile = file(keystore)
                storePassword = System.getenv("LIONREMOTE_KEYSTORE_PASSWORD")
                keyAlias = "lionremote"
                keyPassword = System.getenv("LIONREMOTE_KEYSTORE_PASSWORD")
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = true
            isShrinkResources = true
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
            signingConfig = signingConfigs.findByName("release") ?: signingConfigs.getByName("debug")
        }
    }

    externalNativeBuild {
        cmake {
            path = file("../../CMakeLists.txt")
            version = "3.22.1"
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions { jvmTarget = "17" }
    buildFeatures {
        compose = true
        buildConfig = true
    }
    testOptions { unitTests.isReturnDefaultValues = true }
}

dependencies {
    implementation(platform("androidx.compose:compose-bom:2024.12.01"))
    implementation("androidx.compose.material3:material3")
    implementation("androidx.compose.material:material-icons-extended")
    implementation("androidx.activity:activity-compose:1.9.3")
    implementation("androidx.core:core-ktx:1.15.0")
    testImplementation("junit:junit:4.13.2")
}
