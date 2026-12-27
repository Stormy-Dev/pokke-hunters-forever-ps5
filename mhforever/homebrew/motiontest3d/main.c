// motiontest3d: motiontest's check in 3D. Quads drawn through a perspective projection, each a draw of its own with
// its own world matrix (as a game places its models), at 30 fps: a red one moving right and a green one moving left
// by 8 screen pixels a frame, still blue scenery, and a still white bar. Used to check frame interpolation's 3D paths
// (docs/05-runtime-hle.md §6): the second design (draws matched and their transforms blended) and, with
// MHF_INTERP_V1=1, the first (points placed again). Our own code; GPL-3.0-or-later like the rest of the repository.
#include <pspdisplay.h>
#include <pspgu.h>
#include <pspkernel.h>
#include <stdio.h>

PSP_MODULE_INFO("motiontest3d", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);

#define FRAMES 40
#define DEPTH 12.0f  /* the moving quads' distance: 1 unit is 20 screen pixels there */
#define STEP 0.4f    /* units per game frame: 8 pixels */

static unsigned int __attribute__((aligned(16))) list[262144];

struct Vertex { unsigned int color; float x, y, z; };

// A quad of side 2 around the origin, in each colour; the same memory every frame (a model's vertices).
#define QUAD(c) {{c, -1, -1, 0}, {c, 1, -1, 0}, {c, -1, 1, 0}, {c, 1, -1, 0}, {c, 1, 1, 0}, {c, -1, 1, 0}}
static struct Vertex __attribute__((aligned(16))) red[6] = QUAD(0xFF0000FF);
static struct Vertex __attribute__((aligned(16))) green[6] = QUAD(0xFF00FF00);
static struct Vertex __attribute__((aligned(16))) blue[6] = QUAD(0xFFFF0000);
static struct Vertex __attribute__((aligned(16))) white[6] = QUAD(0xFFFFFFFF);

static void set_matrix(int which, float sx, float sy, float x, float y, float z) {
    ScePspFMatrix4 m = {{sx, 0, 0, 0}, {0, sy, 0, 0}, {0, 0, 1, 0}, {x, y, z, 1}};
    sceGuSetMatrix(which, &m);
}

static void quad(struct Vertex *v, float sx, float sy, float x, float y, float z) {
    set_matrix(GU_MODEL, sx, sy, x, y, z);
    sceGuDrawArray(GU_TRIANGLES, GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_3D, 6, 0, v);
}

int main(void) {
    sceKernelDcacheWritebackAll();
    sceGuInit();
    sceGuStart(GU_DIRECT, list);
    sceGuDrawBuffer(GU_PSM_8888, (void *)0, 512);
    sceGuDispBuffer(480, 272, (void *)0x88000, 512);
    sceGuDepthBuffer((void *)0x110000, 512);
    sceGuOffset(2048 - 240, 2048 - 136);
    sceGuViewport(2048, 2048, 480, 272);
    sceGuDepthRange(65535, 0);
    sceGuScissor(0, 0, 480, 272);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDisable(GU_CULL_FACE);
    sceGuFinish();
    sceGuSync(0, 0);
    sceGuDisplay(GU_TRUE);

    // Square pixels: a unit at distance d is 240 / d pixels wide and as tall. Near 1, far 100.
    const float n = 1.0f, f = 100.0f;
    ScePspFMatrix4 projection = {{1, 0, 0, 0}, {0, 480.0f / 272.0f, 0, 0}, {0, 0, (f + n) / (n - f), -1},
                                 {0, 0, 2.0f * f * n / (n - f), 0}};
    for (int frame = 0; frame < FRAMES; ++frame) {
        sceGuStart(GU_DIRECT, list);
        sceGuClearColor(0xFF202020);
        sceGuClearDepth(0);
        sceGuClear(GU_COLOR_BUFFER_BIT | GU_DEPTH_BUFFER_BIT);
        sceGuSetMatrix(GU_PROJECTION, &projection);
        set_matrix(GU_VIEW, 1, 1, 0, 0, 0);
        // Still scenery further away (rows 176..192): the camera's motion is the one most objects agree on.
        for (int i = 0; i < 6; ++i) quad(blue, 1, 1, -10.0f + 4.0f * (float)i, -6.0f, -30.0f);
        quad(red, 1, 1, -7.0f + STEP * (float)frame, 3.8f, -DEPTH);  // red: from x 80 + 8 * frame, rows 40..80
        quad(green, 1, 1, 9.0f - STEP * (float)frame, -0.2f, -DEPTH); // green: from x 400 - 8 * frame, rows 120..160
        quad(white, 2.5f, 0.3f, -8.5f, -6.0f, -DEPTH);                 // the bar: x 20..120, rows 250..262
        sceGuFinish();
        sceGuSync(0, 0);
        sceDisplayWaitVblankStart();
        sceDisplayWaitVblankStart(); // 30 fps
        sceGuSwapBuffers();
    }
    printf("motiontest3d: done\n");
    sceKernelExitGame();
    return 0;
}
