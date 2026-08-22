-keep class com.an3park.qjsi.QJSIRuntime { *; }
-keep class com.an3park.qjsi.QJSINativeModule { *; }
-keep class com.an3park.qjsi.QJSIValue { *; }
-keep class com.an3park.qjsi.QJSIException { *; }
-keep class com.an3park.qjsi.QJSIValueType { *; }
-keep interface com.an3park.qjsi.QJSIHostFunction { *; }
-keep interface com.an3park.qjsi.QJSIAsyncHostFunction { *; }
-keep interface com.an3park.qjsi.QJSIEventListener { *; }
-keep interface com.an3park.qjsi.QJSIAsyncResultCallback { *; }
-keep interface com.an3park.qjsi.QJSIWorkerScriptResolver { *; }
-keepclassmembers class * implements com.an3park.qjsi.QJSIHostFunction {
    com.an3park.qjsi.QJSIValue invoke(com.an3park.qjsi.QJSIValue[]);
}
-keepclassmembers class * implements com.an3park.qjsi.QJSIAsyncHostFunction {
    void invoke(com.an3park.qjsi.QJSIValue[], kotlin.jvm.functions.Function1, kotlin.jvm.functions.Function1);
}
-keepclassmembers class * implements com.an3park.qjsi.QJSIEventListener {
    void onEvent(com.an3park.qjsi.QJSIValue);
}
-keepclassmembers class * implements com.an3park.qjsi.QJSIAsyncResultCallback {
    void onResult(com.an3park.qjsi.QJSIValue, java.lang.String);
}
