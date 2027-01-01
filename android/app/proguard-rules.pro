# Called from android/native/jni.cxx by name
-keep class io.github.cnmoro.lionremote.core.Native { *; }
-keep interface io.github.cnmoro.lionremote.core.NativeEvents { *; }
-keepclassmembers class * implements io.github.cnmoro.lionremote.core.NativeEvents {
    void on*(...);
    java.lang.String[] askPassword(boolean);
    boolean verify(int, int, java.lang.String);
}
