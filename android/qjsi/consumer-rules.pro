-keep class com.an3park.qjsi.QJSIRuntime { *; }
-keep class com.an3park.qjsi.QJSINativeModule { *; }
-keep class com.an3park.qjsi.QJSIException { *; }
-keep interface com.an3park.qjsi.QJSIHostFunction { *; }
-keep interface com.an3park.qjsi.QJSIAsyncHostFunction { *; }
-keep interface com.an3park.qjsi.QJSIEventListener { *; }
-keep interface com.an3park.qjsi.QJSIAsyncResultCallback { *; }
-keep interface com.an3park.qjsi.QJSIWorkerScriptResolver { *; }
-keepclassmembers class * implements com.an3park.qjsi.QJSIHostFunction {
    java.lang.String invoke(java.lang.String);
}
-keepclassmembers class * implements com.an3park.qjsi.QJSIAsyncHostFunction {
    void invoke(java.lang.String, kotlin.jvm.functions.Function1, kotlin.jvm.functions.Function1);
}
-keepclassmembers class * implements com.an3park.qjsi.QJSIEventListener {
    void onEvent(java.lang.String);
}
-keepclassmembers class * implements com.an3park.qjsi.QJSIAsyncResultCallback {
    void onResult(java.lang.String, java.lang.String);
}
