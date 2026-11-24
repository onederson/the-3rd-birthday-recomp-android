/* Update check on Android: off (no network access requested by the APK). */
#ifndef SR_VERSION
#define SR_VERSION "0.0.0"
#endif
const char *sr_version(void) { return SR_VERSION; }
const char *sr_update_available(void) { return 0; }
void sr_update_check_start(void) {}
