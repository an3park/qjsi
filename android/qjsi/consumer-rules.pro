-keep class com.an3park.qjsi.QJSIRuntime { *; }
-keep class com.an3park.qjsi.QJSIException { *; }
-keep interface com.an3park.qjsi.QJSIHostFunction { *; }
-keep interface com.an3park.qjsi.QJSIWorkerScriptResolver { *; }
-keepclassmembers class * implements com.an3park.qjsi.QJSIHostFunction {
    java.lang.String invoke(java.lang.String);
}
