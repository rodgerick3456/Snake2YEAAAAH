#include <pspkernel.h>
#include <pspdisplay.h>
#include <pspdebug.h>
#include <pspctrl.h>
#include <pspgu.h>
#include <psprtc.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

PSP_MODULE_INFO("NeonSnakePSP", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);

#define SCR_WIDTH   480
#define SCR_HEIGHT  272
#define BUF_WIDTH   512
#define PIXEL_SIZE  4
#define TILE_SIZE   12
#define GRID_COLS   38
#define GRID_ROWS   19
#define OFFSET_X    12
#define OFFSET_Y    34
#define MAX_SNAKE   (GRID_COLS * GRID_ROWS)
#define MAX_PARTS   100

static unsigned int __attribute__((aligned(16))) gulist[262144];

typedef struct { unsigned int color; float x, y, z; } Vertex;
typedef struct { int x, y; } Point;
typedef struct { float x, y, vx, vy, life, max_life, size; unsigned int color; } Particle;
typedef enum { STATE_MENU, STATE_PLAY, STATE_PAUSE, STATE_GAMEOVER } GameState;

static GameState state = STATE_MENU;
static int portal_mode = 0, snake_len = 4, dir_x = 1, dir_y = 0, next_dir_x = 1, next_dir_y = 0;
static Point snake[MAX_SNAKE], food, bonus;
static int bonus_active = 0, score = 0, high_score = 0, combo = 1, has_shield = 0;
static float bonus_timer = 0.0f, combo_timer = 0.0f, move_timer = 0.0f, move_interval = 0.11f;
static float shake_timer = 0.0f, shake_intensity = 0.0f, global_time = 0.0f;
static Particle particles[MAX_PARTS];

static int exit_callback(int arg1, int arg2, void *common) { sceKernelExitGame(); return 0; }
static int callback_thread(SceSize args, void *argp) {
    int cbid = sceKernelCreateCallback("Exit", exit_callback, NULL);
    sceKernelRegisterExitCallback(cbid);
    sceKernelSleepThreadCB();
    return 0;
}

static unsigned int rgba(unsigned char r, unsigned char g, unsigned char b, unsigned char a) {
    return ((unsigned int)a << 24) | ((unsigned int)b << 16) | ((unsigned int)g << 8) | (unsigned int)r;
}

static void draw_rect(float x, float y, float w, float h, unsigned int color) {
    Vertex* v = (Vertex*)sceGuGetMemory(2 * sizeof(Vertex));
    v[0] = (Vertex){color, x, y, 0.0f};
    v[1] = (Vertex){color, x + w, y + h, 0.0f};
    sceGuDrawArray(GU_SPRITES, GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, 2, 0, v);
}

static void trigger_shake(float dur, float inten) { shake_timer = dur; shake_intensity = inten; }

static void spawn_particles(float x, float y, unsigned int col, int cnt, float spd) {
    for (int i = 0; i < MAX_PARTS && cnt > 0; i++) {
        if (particles[i].life <= 0.0f) {
            float ang = ((float)(rand() % 360)) * 3.14159f / 180.0f;
            float s = spd * (0.3f + (float)(rand() % 100) / 100.0f);
            particles[i] = (Particle){x, y, cosf(ang)*s, sinf(ang)*s, 0.4f, 0.4f, 2.0f + (float)(rand() % 3), col};
            cnt--;
        }
    }
}

static int is_occupied(int x, int y) {
    for (int i = 0; i < snake_len; i++) if (snake[i].x == x && snake[i].y == y) return 1;
    return (bonus_active && bonus.x == x && bonus.y == y);
}

static void spawn_food(void) {
    do { food.x = rand() % GRID_COLS; food.y = rand() % GRID_ROWS; } while (is_occupied(food.x, food.y));
}

static void reset_game(void) {
    snake_len = 5;
    int sx = GRID_COLS / 2, sy = GRID_ROWS / 2;
    for (int i = 0; i < snake_len; i++) snake[i] = (Point){sx - i, sy};
    dir_x = 1; dir_y = 0; next_dir_x = 1; next_dir_y = 0;
    score = 0; combo = 1; has_shield = 0; bonus_active = 0;
    move_timer = 0.0f; move_interval = 0.11f;
    memset(particles, 0, sizeof(particles));
    spawn_food();
}

static void init_gu(void) {
    sceGuInit();
    sceGuStart(GU_DIRECT, gulist);
    sceGuDrawBuffer(GU_PSM_8888, (void*)0, BUF_WIDTH);
    sceGuDispBuffer(SCR_WIDTH, SCR_HEIGHT, (void*)(BUF_WIDTH * SCR_HEIGHT * PIXEL_SIZE), BUF_WIDTH);
    sceGuOffset(2048 - (SCR_WIDTH / 2), 2048 - (SCR_HEIGHT / 2));
    sceGuViewport(2048, 2048, SCR_WIDTH, SCR_HEIGHT);
    sceGuScissor(0, 0, SCR_WIDTH, SCR_HEIGHT);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceGuDisable(GU_TEXTURE_2D);
    sceGuFinish();
    sceGuSync(0, 0);
    sceDisplayWaitVblankStart();
    sceGuDisplay(GU_TRUE);
}

static void update_game(float dt, SceCtrlData pad, SceCtrlData old_pad) {
    global_time += dt;
    unsigned int pressed = pad.Buttons & ~old_pad.Buttons;
    if (shake_timer > 0.0f) shake_timer -= dt;

    for (int i = 0; i < MAX_PARTS; i++) {
        if (particles[i].life > 0.0f) {
            particles[i].x += particles[i].vx * dt;
            particles[i].y += particles[i].vy * dt;
            particles[i].vx *= 0.94f; particles[i].vy *= 0.94f;
            particles[i].life -= dt;
        }
    }

    if (state == STATE_MENU) {
        if (pressed & PSP_CTRL_SQUARE) portal_mode = !portal_mode;
        if (pressed & (PSP_CTRL_START | PSP_CTRL_CROSS)) { reset_game(); state = STATE_PLAY; }
        return;
    }
    if (state == STATE_PAUSE) { if (pressed & PSP_CTRL_START) state = STATE_PLAY; return; }
    if (state == STATE_GAMEOVER) {
        if (pressed & (PSP_CTRL_START | PSP_CTRL_CROSS)) { reset_game(); state = STATE_PLAY; }
        return;
    }
    if (pressed & PSP_CTRL_START) { state = STATE_PAUSE; return; }

    int ax = (int)pad.Lx - 128, ay = (int)pad.Ly - 128;
    if (((pad.Buttons & PSP_CTRL_UP) || ay < -55) && dir_y != 1) { next_dir_x = 0; next_dir_y = -1; }
    else if (((pad.Buttons & PSP_CTRL_DOWN) || ay > 55) && dir_y != -1) { next_dir_x = 0; next_dir_y = 1; }
    else if (((pad.Buttons & PSP_CTRL_LEFT) || ax < -55) && dir_x != 1) { next_dir_x = -1; next_dir_y = 0; }
    else if (((pad.Buttons & PSP_CTRL_RIGHT) || ax > 55) && dir_x != -1) { next_dir_x = 1; next_dir_y = 0; }

    if (combo > 1 && (combo_timer -= dt) <= 0.0f) combo = 1;
    if (bonus_active && (bonus_timer -= dt) <= 0.0f) bonus_active = 0;

    int boosting = (pad.Buttons & (PSP_CTRL_CROSS | PSP_CTRL_RTRIGGER)) ? 1 : 0;
    move_timer += dt;
    if (move_timer >= (boosting ? move_interval * 0.5f : move_interval)) {
        move_timer = 0.0f;
        dir_x = next_dir_x; dir_y = next_dir_y;
        int nx = snake[0].x + dir_x, ny = snake[0].y + dir_y;

        if (portal_mode) {
            if (nx < 0) nx = GRID_COLS - 1; else if (nx >= GRID_COLS) nx = 0;
            if (ny < 0) ny = GRID_ROWS - 1; else if (ny >= GRID_ROWS) ny = 0;
        } else if (nx < 0 || nx >= GRID_COLS || ny < 0 || ny >= GRID_ROWS) {
            if (has_shield) { has_shield = 0; trigger_shake(0.2f, 4.0f); }
            else { trigger_shake(0.4f, 8.0f); state = STATE_GAMEOVER; return; }
        }

        for (int i = 0; i < snake_len - 1; i++) {
            if (snake[i].x == nx && snake[i].y == ny) {
                if (has_shield) { has_shield = 0; trigger_shake(0.2f, 4.0f); }
                else { trigger_shake(0.4f, 8.0f); state = STATE_GAMEOVER; return; }
            }
        }

        for (int i = snake_len; i > 0; i--) snake[i] = snake[i - 1];
        snake[0] = (Point){nx, ny};

        if (nx == food.x && ny == food.y) {
            if (snake_len < MAX_SNAKE - 1) snake_len++;
            score += 10 * (boosting ? combo * 2 : combo);
            if (score > high_score) high_score = score;
            if (combo < 8) combo++;
            combo_timer = 4.0f;
            if (move_interval > 0.055f) move_interval -= 0.0015f;
            spawn_particles(OFFSET_X + nx * TILE_SIZE + 6, OFFSET_Y + ny * TILE_SIZE + 6, rgba(255, 40, 150, 255), 20, 90.0f);
            spawn_food();
            if (!bonus_active && rand() % 5 == 0) {
                do { bonus.x = rand() % GRID_COLS; bonus.y = rand() % GRID_ROWS; } while (is_occupied(bonus.x, bonus.y));
                bonus_active = 1; bonus_timer = 6.0f;
            }
        }
        if (bonus_active && nx == bonus.x && ny == bonus.y) {
            bonus_active = 0; has_shield = 1; score += 50 * combo;
        }
    }
}

static void render_scene(void) {
    sceGuStart(GU_DIRECT, gulist);
    sceGuClearColor(rgba(10, 12, 22, 255));
    sceGuClear(GU_COLOR_BUFFER_BIT);

    float sx = shake_timer > 0.0f ? ((float)(rand() % 100) / 50.0f - 1.0f) * shake_intensity : 0.0f;
    float sy = shake_timer > 0.0f ? ((float)(rand() % 100) / 50.0f - 1.0f) * shake_intensity : 0.0f;
    float fw = GRID_COLS * TILE_SIZE, fh = GRID_ROWS * TILE_SIZE;

    draw_rect(OFFSET_X + sx, OFFSET_Y + sy, fw, fh, rgba(16, 20, 36, 255));
    for (int c = 1; c < GRID_COLS; c++) draw_rect(OFFSET_X + c * TILE_SIZE + sx, OFFSET_Y + sy, 1, fh, rgba(28, 36, 62, 255));
    for (int r = 1; r < GRID_ROWS; r++) draw_rect(OFFSET_X + sx, OFFSET_Y + r * TILE_SIZE + sy, fw, 1, rgba(28, 36, 62, 255));

    unsigned int bcol = has_shield ? rgba(255, 215, 0, 255) : (portal_mode ? rgba(0, 220, 255, 255) : rgba(255, 45, 130, 255));
    draw_rect(OFFSET_X - 2 + sx, OFFSET_Y - 2 + sy, fw + 4, 2, bcol);
    draw_rect(OFFSET_X - 2 + sx, OFFSET_Y + fh + sy, fw + 4, 2, bcol);
    draw_rect(OFFSET_X - 2 + sx, OFFSET_Y + sy, 2, fh, bcol);
    draw_rect(OFFSET_X + fw + sx, OFFSET_Y + sy, 2, fh, bcol);

    float fx = OFFSET_X + food.x * TILE_SIZE + sx, fy = OFFSET_Y + food.y * TILE_SIZE + sy;
    draw_rect(fx + 2, fy + 2, TILE_SIZE - 4, TILE_SIZE - 4, rgba(255, 60, 160, 255));

    if (bonus_active) {
        float bx = OFFSET_X + bonus.x * TILE_SIZE + sx, by = OFFSET_Y + bonus.y * TILE_SIZE + sy;
        draw_rect(bx + 1, by + 1, TILE_SIZE - 2, TILE_SIZE - 2, rgba(255, 215, 0, 255));
    }

    for (int i = snake_len - 1; i >= 0; i--) {
        float seg_x = OFFSET_X + snake[i].x * TILE_SIZE + sx;
        float seg_y = OFFSET_Y + snake[i].y * TILE_SIZE + sy;
        unsigned int col = (i == 0) ? (has_shield ? rgba(255, 230, 80, 255) : rgba(0, 255, 190, 255)) : rgba(40, 140, 255, 255);
        draw_rect(seg_x + 1, seg_y + 1, TILE_SIZE - 2, TILE_SIZE - 2, col);
    }

    for (int i = 0; i < MAX_PARTS; i++) {
        if (particles[i].life > 0.0f) {
            float a = particles[i].life / particles[i].max_life;
            draw_rect(particles[i].x + sx, particles[i].y + sy, particles[i].size, particles[i].size, (particles[i].color & 0x00FFFFFF) | ((unsigned int)(a * 255.0f) << 24));
        }
    }

    if (state != STATE_PLAY) draw_rect(70, 68, 340, 140, rgba(8, 10, 18, 220));
    sceGuFinish(); sceGuSync(0, 0);

    pspDebugScreenSetOffset((int)sceGeEdramGetAddr());
    pspDebugScreenSetXY(2, 1);
    pspDebugScreenSetTextColor(0xFFFFFFFF);
    pspDebugScreenPrintf("SCORE: %05d   BEST: %05d   COMBO: x%d  %s", score, high_score, combo, has_shield ? "[SHIELD]" : "");

    if (state == STATE_MENU) {
        pspDebugScreenSetXY(21, 11); pspDebugScreenSetTextColor(0xFFBEFF00); pspDebugScreenPrintf("=== NEON CYBER-SNAKE ===");
        pspDebugScreenSetXY(17, 14); pspDebugScreenSetTextColor(0xFFFFFFFF); pspDebugScreenPrintf("MODE [SQUARE]: %s", portal_mode ? "PORTAL" : "ARCADE");
        pspDebugScreenSetXY(18, 16); pspDebugScreenSetTextColor(0xFF88AAFF); pspDebugScreenPrintf("HOLD [X] OR [R] FOR TURBO");
        pspDebugScreenSetXY(20, 19); pspDebugScreenSetTextColor(0xFF00D7FF); pspDebugScreenPrintf("PRESS [START] TO PLAY");
    } else if (state == STATE_PAUSE) {
        pspDebugScreenSetXY(26, 14); pspDebugScreenSetTextColor(0xFF00D7FF); pspDebugScreenPrintf("== PAUSED ==");
    } else if (state == STATE_GAMEOVER) {
        pspDebugScreenSetXY(24, 12); pspDebugScreenSetTextColor(0xFF5533FF); pspDebugScreenPrintf("CRASHED!");
        pspDebugScreenSetXY(23, 14); pspDebugScreenSetTextColor(0xFFFFFFFF); pspDebugScreenPrintf("SCORE: %d", score);
        pspDebugScreenSetXY(19, 17); pspDebugScreenSetTextColor(0xFFBEFF00); pspDebugScreenPrintf("PRESS [START] TO REBOOT");
    }
    sceDisplayWaitVblankStart();
    sceGuSwapBuffers();
}

int main(void) {
    int thid = sceKernelCreateThread("update_thread", callback_thread, 0x11, 0xFA0, 0, 0);
    if (thid >= 0) sceKernelStartThread(thid, 0, 0);
    pspDebugScreenInit();
    init_gu();

    SceCtrlData pad, old_pad;
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);
    sceCtrlReadBufferPositive(&old_pad, 1);

    u64 freq = sceRtcGetTickResolution(), prev_t, curr_t;
    sceRtcGetCurrentTick(&prev_t);
    srand((unsigned int)prev_t);
    reset_game();

    while (1) {
        sceRtcGetCurrentTick(&curr_t);
        float dt = (float)(curr_t - prev_t) / (float)freq;
        if (dt > 0.05f) dt = 0.05f;
        prev_t = curr_t;

        sceCtrlReadBufferPositive(&pad, 1);
        update_game(dt, pad, old_pad);
        old_pad = pad;
        render_scene();
    }
    sceGuTerm();
    sceKernelExitGame();
    return 0;
}
