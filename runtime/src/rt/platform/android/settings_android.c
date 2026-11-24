/* Android settings panel bridge (SettingsPanel.java). The game thread opens the panel with a
 * JSON snapshot of every setting (sa_show) and, while the game is paused under it, applies the
 * changes the panel queues (sa_poll): settings are only ever touched on the game thread.
 *
 *   Java -> C   SettingsPanel.nativeSet(String key, float value)   (UI thread, queued)
 *   C -> Java   GameActivity.showSettings(String json)            (game thread) */
#include <SDL3/SDL.h>
#include <jni.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#define SA_QUEUE 64
static struct { char key[48]; float val; } s_q[SA_QUEUE];
static int s_qhead, s_qtail;                 /* head == tail: empty */
static pthread_mutex_t s_qlock = PTHREAD_MUTEX_INITIALIZER;

JNIEXPORT void JNICALL Java_org_t3brecomp_port_SettingsPanel_nativeSet(JNIEnv *env, jclass cls,
                                                                       jstring key, jfloat val) {
    (void)cls;
    const char *k = (*env)->GetStringUTFChars(env, key, NULL);
    if (!k) return;
    pthread_mutex_lock(&s_qlock);
    const int next = (s_qtail + 1) % SA_QUEUE;
    if (next != s_qhead) {                   /* full: drop (the panel sends one change per tap) */
        SDL_strlcpy(s_q[s_qtail].key, k, sizeof(s_q[0].key));
        s_q[s_qtail].val = val;
        s_qtail = next;
    }
    pthread_mutex_unlock(&s_qlock);
    (*env)->ReleaseStringUTFChars(env, key, k);
}

/* Next queued change: 1 and key/value, or 0 when the queue is empty. */
int sa_poll(char *key, int cap, float *val) {
    int got = 0;
    pthread_mutex_lock(&s_qlock);
    if (s_qhead != s_qtail) {
        SDL_strlcpy(key, s_q[s_qhead].key, (size_t)cap);
        *val = s_q[s_qhead].val;
        s_qhead = (s_qhead + 1) % SA_QUEUE;
        got = 1;
    }
    pthread_mutex_unlock(&s_qlock);
    return got;
}

/* GameActivity's class, kept from JNI_OnLoad: it runs on the Java thread that loads libmain.so,
 * whose class loader sees the app's classes. (From the game thread FindClass only sees the system
 * classes, and SDL_GetAndroidActivity returns NULL there.) */
static jclass s_act_cls;
static jmethodID s_show, s_refresh;

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void *reserved) {
    (void)reserved;
    JNIEnv *env = NULL;
    if ((*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6) != JNI_OK || !env) return JNI_VERSION_1_6;
    jclass c = (*env)->FindClass(env, "org/t3brecomp/port/GameActivity");
    if (c) {
        s_act_cls = (jclass)(*env)->NewGlobalRef(env, c);
        s_show = (*env)->GetStaticMethodID(env, c, "showSettingsStatic", "(Ljava/lang/String;)V");
        s_refresh = (*env)->GetStaticMethodID(env, c, "setRefreshStatic", "(I)V");
        (*env)->DeleteLocalRef(env, c);
    }
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    return JNI_VERSION_1_6;
}

/* The Java call itself, on a thread of its own: the game thread runs guest code on fibers with
 * small stacks, and calling into the JVM from one overflowed it (StackOverflowError). */
static const char *s_json;
static int s_show_ok;
static void *show_thread(void *arg) {
    (void)arg;
    s_show_ok = 0;
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();     /* attaches this thread */
    if (!env || !s_act_cls || !s_show) {
        fprintf(stderr, "settings: Java panel unavailable (env %p, class %p)\n", (void *)env, (void *)s_act_cls);
        return NULL;
    }
    jstring js = (*env)->NewStringUTF(env, s_json);
    (*env)->CallStaticVoidMethod(env, s_act_cls, s_show, js);
    (*env)->DeleteLocalRef(env, js);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionDescribe(env); (*env)->ExceptionClear(env);
        fprintf(stderr, "settings: Java panel failed, using the built-in menu\n");
        return NULL;
    }
    s_show_ok = 1;
    return NULL;
}

/* Open the panel. Returns 0 if the Java side is unavailable (the caller falls back). */
int sa_show(const char *json) {
    pthread_mutex_lock(&s_qlock);
    s_qhead = s_qtail = 0;                    /* changes from a previous panel are stale */
    pthread_mutex_unlock(&s_qlock);
    s_json = json;
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 1 << 20);
    const int r = pthread_create(&t, &at, show_thread, NULL);
    pthread_attr_destroy(&at);
    if (r != 0) return 0;
    pthread_join(t, NULL);
    return s_show_ok;
}

/* ---- display refresh rate ---------------------------------------------------------------- */
extern void sdl3vk_set_display_hz(float hz);
JNIEXPORT void JNICALL Java_org_t3brecomp_port_GameActivity_nativeDisplayHz(JNIEnv *env, jclass cls, jfloat hz) {
    (void)env; (void)cls;
    static float last = 0.0f;
    if (hz != last) { fprintf(stderr, "display: %.1f Hz\n", hz); last = hz; }
    sdl3vk_set_display_hz(hz);
}

static int s_refresh_hz;
static void *refresh_thread(void *arg) {
    (void)arg;
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    if (!env || !s_act_cls || !s_refresh) return NULL;
    (*env)->CallStaticVoidMethod(env, s_act_cls, s_refresh, (jint)s_refresh_hz);
    if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionDescribe(env); (*env)->ExceptionClear(env); }
    return NULL;
}

/* Ask the activity for a display mode of `hz` (0: the highest). Returns at once (UI thread). */
void sa_set_refresh(int hz) {
    s_refresh_hz = hz;
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 1 << 20);
    if (pthread_create(&t, &at, refresh_thread, NULL) == 0) pthread_join(t, NULL);
    pthread_attr_destroy(&at);
}
