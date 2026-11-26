/* JNI bridge for org.t3brecomp.port.NativeTools.decryptEboot -> t3b_eboot_decrypt. */
#include <jni.h>
#include "eboot_decrypt.h"

extern "C" JNIEXPORT jstring JNICALL
Java_org_t3brecomp_port_NativeTools_decryptEboot(JNIEnv *env, jclass cls, jstring iso, jstring outElf) {
    (void)cls;
    if (!iso || !outElf) {
        return env->NewStringUTF("invalid path argument");
    }

    const char *iso_c = env->GetStringUTFChars(iso, nullptr);
    if (!iso_c) {
        return nullptr; /* JVM threw OutOfMemoryError */
    }
    const char *out_c = env->GetStringUTFChars(outElf, nullptr);
    if (!out_c) {
        env->ReleaseStringUTFChars(iso, iso_c);
        return nullptr; /* JVM threw OutOfMemoryError */
    }

    char err[512] = {};
    int rc = t3b_eboot_decrypt(iso_c, out_c, err, (int)sizeof(err));

    env->ReleaseStringUTFChars(outElf, out_c);
    env->ReleaseStringUTFChars(iso, iso_c);

    if (rc == 0) {
        return nullptr;
    }
    return env->NewStringUTF(err[0] ? err : "eboot decryption failed");
}
