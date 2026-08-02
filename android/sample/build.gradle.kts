plugins {
    id("com.android.application")
}

android {
    namespace = "com.an3park.qjsi.sample"
    compileSdk = 36

    defaultConfig {
        applicationId = "com.an3park.qjsi.sample"
        minSdk = 24
        targetSdk = 36
        versionCode = 1
        versionName = "1.0"
    }
}

dependencies {
    implementation(project(":qjsi"))
}
