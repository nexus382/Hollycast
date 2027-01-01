// Portions Copyright 2026 The Hollycast Authors
plugins {
    alias(libs.plugins.android.application)
}

fun gitVersionName(): String {
    return providers.exec {
        commandLine("git", "describe", "--tags", "--always")
    }.standardOutput.asText.get().trim()
}

// APKs follow Hollycast's Master/Dev track. Store bundles must opt out explicitly.
val githubUpdates = providers.gradleProperty("githubUpdates").map { it.toBooleanStrict() }.getOrElse(true)

// AGP assigns a distinct output directory for each build variant.
abstract class StageHollycastAssets : Sync() {
    @get:OutputDirectory
    abstract val outputDirectory: DirectoryProperty
}

android {
    // Keep already-compressed archives directly mappable, particularly the CJK font.
    androidResources.noCompress += "zip"
    providers.gradleProperty("remotePlayCloudflaredJniLibs").orNull?.let { directory ->
        sourceSets.getByName("main").jniLibs.srcDir(directory)
        packaging.jniLibs.keepDebugSymbols += "**/libhollycast_cloudflared.so"
    }
    providers.gradleProperty("remotePlayNotices").orNull?.let { directory ->
        sourceSets.getByName("main").assets.srcDir(directory)
    }
    namespace = "com.hollycast.emulator"
    buildFeatures { buildConfig = true }
    ndkVersion = "30.0.16248370"
    compileSdk {
        version = release(37)
    }

    defaultConfig {
        buildConfigField("boolean", "GITHUB_UPDATES", githubUpdates.toString())
        applicationId = "com.hollycast.emu"
        minSdk = 21
        // Target 37 requires runtime ACCESS_LOCAL_NETWORK handling for LAN play and Phone VMU.
        targetSdk = 36
        versionCode = 8
        versionName = gitVersionName()
        vectorDrawables.useSupportLibrary = true

        externalNativeBuild {
            cmake {
                arguments += "-DHOLLYCAST_APK_ASSETS=ON"
                arguments += "-DANDROID_ARM_MODE=arm"
                arguments += "-DUSE_OPENMP=OFF"
                arguments += "-DANDROID_WEAK_API_DEFS=ON"
                providers.gradleProperty("remotePlayAndroidOpenSslDir").orNull?.let { directory ->
                    arguments += "-DHOLLYCAST_ANDROID_WEBRTC_OPENSSL=$directory"
                }
            }
        }

        testInstrumentationRunner = "androidx.test.runner.AndroidJUnitRunner"
    }

    // GitHub APKs use Android's package installer. Store bundles omit this permission.
    if (githubUpdates) {
        sourceSets.configureEach {
            if (name in listOf("debug", "release", "developerRelease"))
                manifest.srcFile("src/github/AndroidManifest.xml")
        }
    }

    signingConfigs {
        getByName("debug") {
            storeFile = file("../debug.keystore")
        }
        create("release") {
            storeFile = file("../playstore.jks")
            storePassword = System.getenv("ANDROID_KEYSTORE_PASSWORD")
            keyAlias = "uploadkey"
            keyPassword = System.getenv("ANDROID_KEYSTORE_PASSWORD")
        }
    }

    buildTypes {
        getByName("debug") {
            applicationIdSuffix = ".networktest"
        }
        release {
            isMinifyEnabled = false
            proguardFiles(
                getDefaultProguardFile("proguard-android-optimize.txt"),
                "proguard-rules.pro"
            )
            signingConfig = signingConfigs.getByName("release")
        }

        // Release build for local development.
        create("developerRelease") {
            applicationIdSuffix = ".networktest"
            initWith(getByName("release"))
            signingConfig = signingConfigs.getByName("debug")
            // Causes error "Build type isn't debuggable"
            // to prevent accidentally debugging a painful-to-debug build.
            // Enable this locally if you need it.
            isDebuggable = false
            isJniDebuggable = false
            matchingFallbacks += "release"
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_11
        targetCompatibility = JavaVersion.VERSION_11
    }
    externalNativeBuild {
        cmake {
            path = file("../../../CMakeLists.txt")
            version = "3.22.1"
        }
    }
    packaging {
        jniLibs {
            // not used
            excludes += "lib/*/libz.so"
            // This is necessary for libadrenotools custom driver loading
            useLegacyPackaging = true
        }
        resources {
            excludes += "META-INF/DEPENDENCIES"
        }
    }
}

androidComponents {
    onVariants { variant ->
        // Store architecture-independent resources once. The native index still
        // controls the visible names and directories, including the theme version.
        val source = rootProject.layout.projectDirectory.dir("../..")
        val stageAssets = tasks.register<StageHollycastAssets>("stage${variant.name.replaceFirstChar { it.uppercase() }}HollycastAssets") {
            into(outputDirectory)
            into("hollycast") {
                from(source.dir("resources")) {
                    include("flash/*.zip", "picture/*.png", "picture/*.jpg", "shaders/library.zip",
                        "sounds/retroachievements/*.wav", "themes/*.json", "i18n/*.po")
                }
                from(source.dir("fonts")) {
                    include("*.zip")
                    into("fonts")
                }
                from(source.dir("themes")) { into("library-themes") }
            }
        }
        variant.sources.assets!!.addGeneratedSourceDirectory(stageAssets, StageHollycastAssets::outputDirectory)

        variant.outputs.forEach { output ->
            output.outputFileName.set("Hollycast-${variant.name}.apk")
        }
    }
}

dependencies {
    implementation("com.google.android.play:app-update:2.1.0")
    implementation(libs.appcompat)
    implementation(libs.commons.lang3)
    implementation(libs.httpclient5)
    implementation(libs.slf4j.android)
    implementation(fileTree("libs") { include("*.aar", "*.jar") })
    implementation(libs.documentfile)
    testImplementation(libs.junit)
    // JDK 25 unit tests require Mockito with Byte Buddy 1.17 or newer.
    testImplementation("org.mockito:mockito-core:5.18.0")
    testImplementation("org.json:json:20240303")
    androidTestImplementation(libs.espresso.core)
    androidTestImplementation(libs.ext.junit)
}
