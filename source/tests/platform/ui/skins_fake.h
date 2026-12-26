/* Model the six writable CTK slots and GLL ownership. */
static struct {
 void *slot[12]; char surfaces[12], image;
 unsigned checks, calls, height, live, images, fail_at, stage, bad_pin;
} sf;
void **ub_test_flat_slots(void) { sf.checks++; return sf.bad_pin ? 0 : sf.slot; }
void *GLL_System_Get(void) { return &sf; }
void *GLL_System_CreateImageFromFile(void *sys, const char *path) {
 (void)sys; sf.calls++;
 if (sf.calls == sf.fail_at && !sf.stage) return 0;
 sf.height = strstr(path, "btn_F_flat") ? 72 : 60; sf.images++; return &sf.image;
}
int GLL_Image_GetSurfaceDescription(void *image, uint32_t *desc) {
 (void)image; desc[2] = 60; desc[3] = sf.height;
 if (sf.calls == sf.fail_at && sf.stage == 2) desc[2]++;
 return sf.calls == sf.fail_at && sf.stage == 1;
}
void *GLL_System_CreateSurface(void *sys, const uint32_t *desc) {
 (void)sys;
 if (desc[0] != 8 || desc[18] != 1 || (sf.calls == sf.fail_at && sf.stage == 3)) return 0;
 sf.live++; return &sf.surfaces[sf.calls % 12];
}
int GLL_Image_RenderTo(void *image, void *surface, const void *rect) {
 return !image || !surface || rect || (sf.calls == sf.fail_at && sf.stage == 4);
}
int GLL_Object_Release(void *obj) { if (obj == &sf.image) sf.images--; else sf.live--; return 0; }
