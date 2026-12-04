#include <pspkernel.h>
#include <pspdisplay.h>
#include <pspdebug.h>
#include <pspctrl.h>
#include <pspgu.h>
#include <pspgum.h>
#include <psprtc.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>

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
#define MAX_PARTS   120

static unsigned int __attribute__((aligned(16))) gulist[262144];

typedef struct {
    unsigned int color;
    float x, y, z;
} Vertex;

typedef struct {
    int x, y;
} Point;

typedef struct {
    float x, y, vx, vy;
    float life, max_life;
    unsigned int color;
    float size;
} Particle;

typedef enum {
    STATE_MENU,
    STATE_PLAY,
    STATE_PAUSE,
    STATE_GAMEOVER
} GameState;

// Глобальное состояние игры
static GameState state = STATE_MENU;
static int portal_mode = 0; // 0 = стены убивают, 1 = телепорт через края

static Point snake[MAX_SNAKE];
static Point prev_snake[MAX_SNAKE];
static int snake_len = 4;
static int dir_x = 1, dir_y = 0;
static int next_dir_x = 1, next_dir_y = 0;

static Point food;
static Point bonus;
static int bonus_active = 0;
static float bonus_timer = 0.0f;

static int score = 0;
static int high_score = 0;
static int combo = 1;
static float combo_timer = 0.0f;
static int has_shield = 0;

static float move_timer = 0.0f;
static float move_interval = 0.11f;
static float shake_timer = 0.0f;
static float shake_intensity = 0.0f;
static float global_time = 0.0f;

static Particle particles[MAX_PARTS];

// Callback выхода по кнопке HOME
static int exit_callback(int arg1, int arg2, void *common) {
    sceKernelExitGame();
    return 0;
}

static int callback_thread(SceSize args, void *argp) {
    int cbid = sceKernelCreateCallback("Exit Callback", exit_callback, NULL);
    sceKernelRegisterExitCallback(cbid);
    sceKernelSleepThreadCB();
    return 0;
}

static void setup_callbacks(void) {
    int thid = sceKernelCreateThread("update_thread", callback_thread, 0x11, 0xFA0, 0, 0);
    if (thid >= 0) sceKernelStartThread(thid, 0, 0);
}

// Утилиты цвета ABGR (формат PSP GU)
static unsigned int rgba(unsigned char r, unsigned char g, unsigned char b, unsigned char a) {
    return ((unsigned int)a << 24) | ((unsigned int)b << 16) | ((unsigned int)g << 8) | (unsigned int)r;
}

static unsigned int lerp_color(unsigned int c1, unsigned int c2, float t) {
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    unsigned char r1 = c1 & 0xFF, g1 = (c1 >> 8) & 0xFF, b1 = (c1 >> 16) & 0xFF, a1 = (c1 >> 24) & 0xFF;
    unsigned char r2 = c2 & 0xFF, g2 = (c2 >> 8) & 0xFF, b2 = (c2 >> 16) & 0xFF, a2 = (c2 >> 24) & 0xFF;
    return rgba(
        (unsigned char)(r1 + (r2 - r1) * t),
        (unsigned char)(g1 + (g2 - g1) * t),
        (unsigned char)(b1 + (b2 - b1) * t),
        (unsigned char)(a1 + (a2 - a1) * t)
    );
}

// Аппаратная отрисовка 2D-прямоугольника через GU
static void draw_rect(float x, float y, float w, float h, unsigned int color) {
    Vertex* vertices = (Vertex*)sceGuGetMemory(2 * sizeof(Vertex));
    vertices[0].color = color;
    vertices[0].x = x;
    vertices[0].y = y;
    vertices[0].z = 0.0f;

    vertices[1].color = color;
    vertices[1].x = x + w;
    vertices[1].y = y + h;
    vertices[1].z = 0.0f;

    sceGuDrawArray(GU_SPRITES, GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, 2, 0, vertices);
}

static void draw_rect_outline(float x, float y, float w, float h, float thick, unsigned int color) {
    draw_rect(x, y, w, thick, color);
    draw_rect(x, y + h - thick, w, thick, color);
    draw_rect(x, y, thick, h, color);
    draw_rect(x + w - thick, y, thick, h, color);
}

static void trigger_shake(float duration, float intensity) {
    shake_timer = duration;
    shake_intensity = intensity;
}

static void spawn_particles(float x, float y, unsigned int color, int count, float speed) {
    for (int i = 0; i < MAX_PARTS && count > 0; i++) {
        if (particles[i].life <= 0.0f) {
            float angle = ((float)(rand() % 360)) * 3.14159f / 180.0f;
            float spd = speed * (0.3f + ((float)(rand() % 100)) / 100.0f);
            particles[i].x = x;
            particles[i].y = y;
            particles[i].vx = cosf(angle) * spd;
            particles[i].vy = sinf(angle) * spd;
            particles[i].max_life = 0.35f + ((float)(rand() % 40)) / 100.0f;
            particles[i].life = particles[i].max_life;
            particles[i].color = color;
            particles[i].size = 2.0f + (float)(rand() % 4);
            count--;
        }
    }
}

static int is_occupied(int x, int y) {
    for (int i = 0; i < snake_len; i++) {
        if (snake[i].x == x && snake[i].y == y) return 1;
    }
    if (bonus_active && bonus.x == x && bonus.y == y) return 1;
    return 0;
}

static void spawn_food(void) {
    do {
        food.x = rand() % GRID_COLS;
        food.y = rand() % GRID_ROWS;
    } while (is_occupied(food.x, food.y));
}

static void spawn_bonus(void) {
    do {
        bonus.x = rand() % GRID_COLS;
        bonus.y = rand() % GRID_ROWS;
    } while (is_occupied(bonus.x, bonus.y) || (bonus.x == food.x && bonus.y == food.y));
    bonus_active = 1;
    bonus_timer = 7.0f;
}

static void reset_game(void) {
    snake_len = 5;
    int start_x = GRID_COLS / 2;
    int start_y = GRID_ROWS / 2;
    for (int i = 0; i < snake_len; i++) {
        snake[i].x = start_x - i;
        snake[i].y = start_y;
        prev_snake[i] = snake[i];
    }
    dir_x = 1; dir_y = 0;
    next_dir_x = 1; next_dir_y = 0;
    score = 0;
    combo = 1;
    combo_timer = 0.0f;
    has_shield = 0;
    bonus_active = 0;
    move_timer = 0.0f;
    move_interval = 0.11f;
    memset(particles, 0, sizeof(particles));
    spawn_food();
}

static void init_gu(void) {
    sceGuInit();
    sceGuStart(GU_DIRECT, gulist);
    sceGuDrawBuffer(GU_PSM_8888, (void*)0, BUF_WIDTH);
    sceGuDispBuffer(SCR_WIDTH, SCR_HEIGHT, (void*)(BUF_WIDTH * SCR_HEIGHT * PIXEL_SIZE), BUF_WIDTH);
    sceGuDepthBuffer((void*)(BUF_WIDTH * SCR_HEIGHT * PIXEL_SIZE * 2), BUF_WIDTH);

    sceGuOffset(2048 - (SCR_WIDTH / 2), 2048 - (SCR_HEIGHT / 2));
    sceGuViewport(2048, 2048, SCR_WIDTH, SCR_HEIGHT);
    sceGuScissor(0, 0, SCR_WIDTH, SCR_HEIGHT);
    sceGuEnable(GU_SCISSOR_TEST);

    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceGuDisable(GU_TEXTURE_2D);
    sceGuDisable(GU_DEPTH_TEST);

    sceGuFinish();
    sceGuSync(0, 0);
    sceDisplayWaitVblankStart();
    sceGuDisplay(GU_TRUE);
}

static void update_game(float dt, SceCtrlData pad, SceCtrlData old_pad) {
    global_time += dt;
    unsigned int pressed = pad.Buttons & ~old_pad.Buttons;

    if (shake_timer > 0.0f) {
        shake_timer -= dt;
        if (shake_timer < 0.0f) shake_timer = 0.0f;
    }

    // Обновление частиц
    for (int i = 0; i < MAX_PARTS; i++) {
        if (particles[i].life > 0.0f) {
            particles[i].x += particles[i].vx * dt;
            particles[i].y += particles[i].vy * dt;
            particles[i].vx *= 0.94f;
            particles[i].vy *= 0.94f;
            particles[i].life -= dt;
        }
    }

    if (state == STATE_MENU) {
        if (pressed & PSP_CTRL_SQUARE) {
            portal_mode = !portal_mode;
        }
        if (pressed & (PSP_CTRL_START | PSP_CTRL_CROSS)) {
            reset_game();
            state = STATE_PLAY;
        }
        return;
    }

    if (state == STATE_PAUSE) {
        if (pressed & PSP_CTRL_START) state = STATE_PLAY;
        return;
    }

    if (state == STATE_GAMEOVER) {
        if (pressed & (PSP_CTRL_START | PSP_CTRL_CROSS)) {
            reset_game();
            state = STATE_PLAY;
        }
        return;
    }

    // STATE_PLAY
    if (pressed & PSP_CTRL_START) {
        state = STATE_PAUSE;
        return;
    }

    // Ввод направления (D-Pad + Аналоговый стик)
    int ax = (int)pad.Lx - 128;
    int ay = (int)pad.Ly - 128;

    if (((pad.Buttons & PSP_CTRL_UP) || ay < -55) && dir_y != 1) {
        next_dir_x = 0; next_dir_y = -1;
    } else if (((pad.Buttons & PSP_CTRL_DOWN) || ay > 55) && dir_y != -1) {
        next_dir_x = 0; next_dir_y = 1;
    } else if (((pad.Buttons & PSP_CTRL_LEFT) || ax < -55) && dir_x != 1) {
        next_dir_x = -1; next_dir_y = 0;
    } else if (((pad.Buttons & PSP_CTRL_RIGHT) || ax > 55) && dir_x != -1) {
        next_dir_x = 1; next_dir_y = 0;
    }

    // Таймер комбо
    if (combo > 1) {
        combo_timer -= dt;
        if (combo_timer <= 0.0f) {
            combo = 1;
            combo_timer = 0.0f;
        }
    }

    // Таймер золотого бонуса
    if (bonus_active) {
        bonus_timer -= dt;
        if (bonus_timer <= 0.0f) bonus_active = 0;
    }

    // Турбо-ускорение на X или R
    int boosting = (pad.Buttons & (PSP_CTRL_CROSS | PSP_CTRL_RTRIGGER)) ? 1 : 0;
    float current_interval = boosting ? (move_interval * 0.52f) : move_interval;

    move_timer += dt;
    if (move_timer >= current_interval) {
        move_timer -= current_interval;

        for (int i = 0; i < snake_len; i++) {
            prev_snake[i] = snake[i];
        }

        dir_x = next_dir_x;
        dir_y = next_dir_y;

        int nx = snake[0].x + dir_x;
        int ny = snake[0].y + dir_y;

        // Проверка границ поля
        if (portal_mode) {
            if (nx < 0) nx = GRID_COLS - 1;
            if (nx >= GRID_COLS) nx = 0;
            if (ny < 0) ny = GRID_ROWS - 1;
            if (ny >= GRID_ROWS) ny = 0;
        } else {
            if (nx < 0 || nx >= GRID_COLS || ny < 0 || ny >= GRID_ROWS) {
                if (has_shield) {
                    has_shield = 0;
                    trigger_shake(0.25f, 5.0f);
                    if (nx < 0) nx = GRID_COLS - 1;
                    else if (nx >= GRID_COLS) nx = 0;
                    if (ny < 0) ny = GRID_ROWS - 1;
                    else if (ny >= GRID_ROWS) ny = 0;
                } else {
                    trigger_shake(0.45f, 8.0f);
                    spawn_particles(OFFSET_X + snake[0].x * TILE_SIZE + 6, OFFSET_Y + snake[0].y * TILE_SIZE + 6, rgba(255, 50, 100, 255), 45, 130.0f);
                    state = STATE_GAMEOVER;
                    return;
                }
            }
        }

        // Проверка столкновения с телом
        int hit_self = 0;
        for (int i = 0; i < snake_len - 1; i++) {
            if (snake[i].x == nx && snake[i].y == ny) {
                hit_self = 1;
                break;
            }
        }

        if (hit_self) {
            if (has_shield) {
                has_shield = 0;
                trigger_shake(0.25f, 5.0f);
                spawn_particles(OFFSET_X + nx * TILE_SIZE + 6, OFFSET_Y + ny * TILE_SIZE + 6, rgba(0, 220, 255, 255), 25, 90.0f);
            } else {
                trigger_shake(0.45f, 8.0f);
                spawn_particles(OFFSET_X + snake[0].x * TILE_SIZE + 6, OFFSET_Y + snake[0].y * TILE_SIZE + 6, rgba(255, 50, 100, 255), 45, 130.0f);
                state = STATE_GAMEOVER;
                return;
            }
        }

        // Сдвиг сегментов
        for (int i = snake_len; i > 0; i--) {
            snake[i] = snake[i - 1];
        }
        snake[0].x = nx;
        snake[0].y = ny;
        prev_snake[0] = snake[1];

        // След от турбо
        if (boosting) {
            spawn_particles(
                OFFSET_X + snake[snake_len - 1].x * TILE_SIZE + 6,
                OFFSET_Y + snake[snake_len - 1].y * TILE_SIZE + 6,
                rgba(0, 255, 200, 180), 2, 30.0f
            );
        }

        // Поедание обычной еды
        if (nx == food.x && ny == food.y) {
            if (snake_len < MAX_SNAKE - 1) snake_len++;
            prev_snake[snake_len - 1] = snake[snake_len - 1];

            int mult = boosting ? combo * 2 : combo;
            score += 10 * mult;
            if (score > high_score) high_score = score;

            if (combo < 8) combo++;
            combo_timer = 4.2f;

            if (move_interval > 0.055f) move_interval -= 0.0018f;

            trigger_shake(0.12f, 2.5f);
            spawn_particles(OFFSET_X + nx * TILE_SIZE + 6, OFFSET_Y + ny * TILE_SIZE + 6, rgba(255, 40, 150, 255), 22, 95.0f);
            spawn_food();

            if (!bonus_active && (rand() % 4 == 0)) {
                spawn_bonus();
            }
        }

        // Поедание золотого энергоблока
        if (bonus_active && nx == bonus.x && ny == bonus.y) {
            bonus_active = 0;
            has_shield = 1;
            score += 50 * combo;
            if (score > high_score) high_score = score;
            move_interval += 0.008f; // немного замедляем для комфорта
            if (move_interval > 0.11f) move_interval = 0.11f;

            trigger_shake(0.20f, 4.0f);
            spawn_particles(OFFSET_X + nx * TILE_SIZE + 6, OFFSET_Y + ny * TILE_SIZE + 6, rgba(255, 215, 0, 255), 35, 115.0f);
        }
    }
}

static void render_scene(void) {
    sceGuStart(GU_DIRECT, gulist);

    // Глубокий киберпанк-фон
    sceGuClearColor(rgba(10, 12, 22, 255));
    sceGuClear(GU_COLOR_BUFFER_BIT);

    float sx = 0.0f, sy = 0.0f;
    if (shake_timer > 0.0f) {
        sx = ((float)(rand() % 100) / 50.0f - 1.0f) * shake_intensity;
        sy = ((float)(rand() % 100) / 50.0f - 1.0f) * shake_intensity;
    }

    float field_w = GRID_COLS * TILE_SIZE;
    float field_h = GRID_ROWS * TILE_SIZE;

    // Подложка игрового поля
    draw_rect(OFFSET_X + sx, OFFSET_Y + sy, field_w, field_h, rgba(16, 20, 36, 255));

    // Неоновая сетка
    unsigned int grid_col = rgba(28, 36, 62, 255);
    for (int c = 1; c < GRID_COLS; c++) {
        draw_rect(OFFSET_X + c * TILE_SIZE + sx, OFFSET_Y + sy, 1, field_h, grid_col);
    }
    for (int r = 1; r < GRID_ROWS; r++) {
        draw_rect(OFFSET_X + sx, OFFSET_Y + r * TILE_SIZE + sy, field_w, 1, grid_col);
    }

    // Неоновая рамка поля (меняет цвет в зависимости от режима и щита)
    unsigned int border_col = portal_mode ? rgba(0, 220, 255, 255) : rgba(255, 45, 130, 255);
    if (has_shield) border_col = rgba(255, 215, 0, 255);
    draw_rect_outline(OFFSET_X - 2 + sx, OFFSET_Y - 2 + sy, field_w + 4, field_h + 4, 2.0f, border_col);

    // Полоса таймера комбо в верхней панели
    if (combo > 1 && state == STATE_PLAY) {
        float ratio = combo_timer / 4.2f;
        draw_rect(OFFSET_X, 26, field_w * ratio, 4, rgba(0, 255, 180, 255));
    }

    // Еда (пульсирующий неоновый кристалл)
    float pulse = sinf(global_time * 8.0f) * 1.5f;
    float fx = OFFSET_X + food.x * TILE_SIZE + sx;
    float fy = OFFSET_Y + food.y * TILE_SIZE + sy;
    draw_rect(fx - pulse, fy - pulse, TILE_SIZE + pulse * 2, TILE_SIZE + pulse * 2, rgba(255, 40, 140, 90));
    draw_rect(fx + 2, fy + 2, TILE_SIZE - 4, TILE_SIZE - 4, rgba(255, 60, 160, 255));
    draw_rect(fx + 4, fy + 4, 3, 3, rgba(255, 220, 240, 255));

    // Золотой бонус-щит
    if (bonus_active) {
        float bx = OFFSET_X + bonus.x * TILE_SIZE + sx;
        float by = OFFSET_Y + bonus.y * TILE_SIZE + sy;
        float bpulse = cosf(global_time * 12.0f) * 2.0f;
        draw_rect(bx - bpulse, by - bpulse, TILE_SIZE + bpulse * 2, TILE_SIZE + bpulse * 2, rgba(255, 215, 0, 110));
        draw_rect(bx + 1, by + 1, TILE_SIZE - 2, TILE_SIZE - 2, rgba(255, 215, 0, 255));
    }

    // Отрисовка змейки с плавным градиентом от головы к хвосту
    unsigned int head_col = has_shield ? rgba(255, 230, 80, 255) : rgba(0, 255, 190, 255);
    unsigned int tail_col = rgba(40, 90, 255, 255);

    for (int i = snake_len - 1; i >= 0; i--) {
        float t = (float)i / (float)(snake_len > 1 ? snake_len - 1 : 1);
        unsigned int seg_col = lerp_color(head_col, tail_col, t);

        float seg_x = OFFSET_X + snake[i].x * TILE_SIZE + sx;
        float seg_y = OFFSET_Y + snake[i].y * TILE_SIZE + sy;
        float pad = (i == 0) ? 0.5f : (1.0f + t * 1.5f);

        // Внешнее свечение сегмента
        draw_rect(seg_x - 1, seg_y - 1, TILE_SIZE + 2, TILE_SIZE + 2, (seg_col & 0x00FFFFFF) | 0x35000000);
        // Основное тело
        draw_rect(seg_x + pad, seg_y + pad, TILE_SIZE - pad * 2, TILE_SIZE - pad * 2, seg_col);

        // Глаза на голове
        if (i == 0) {
            unsigned int eye_col = rgba(10, 12, 22, 255);
            float ex1 = seg_x + 3, ey1 = seg_y + 3;
            float ex2 = seg_x + 7, ey2 = seg_y + 3;
            if (dir_y == 1) { ey1 += 4; ey2 += 4; }
            else if (dir_x == -1) { ex2 = ex1; ey2 = seg_y + 7; }
            else if (dir_x == 1) { ex1 += 4; ex2 = ex1; ey2 = seg_y + 7; }
            draw_rect(ex1, ey1, 2, 2, eye_col);
            draw_rect(ex2, ey2, 2, 2, eye_col);
        }
    }

    // Частицы
    for (int i = 0; i < MAX_PARTS; i++) {
        if (particles[i].life > 0.0f) {
            float alpha = particles[i].life / particles[i].max_life;
            unsigned int col = (particles[i].color & 0x00FFFFFF) | ((unsigned int)(alpha * 255.0f) << 24);
            draw_rect(particles[i].x + sx, particles[i].y + sy, particles[i].size, particles[i].size, col);
        }
    }

    // Затемнение под оверлеи меню/паузы
    if (state != STATE_PLAY) {
        draw_rect(70, 68, 340, 140, rgba(8, 10, 18, 220));
        draw_rect_outline(70, 68, 340, 140, 2.0f, rgba(0, 255, 190, 255));
    }

    sceGuFinish();
    sceGuSync(0, 0);

    // Поверх GU выводим четкий HUD через отладочный буфер экрана
    pspDebugScreenSetOffset((int)sceGeEdramGetAddr());
    pspDebugScreenSetXY(2, 1);
    pspDebugScreenSetTextColor(0xFFFFFFFF);
    pspDebugScreenPrintf("SCORE: %05d   BEST: %05d   COMBO: x%d  %s",
        score, high_score, combo, has_shield ? "[SHIELD]" : "");

    if (state == STATE_MENU) {
        pspDebugScreenSetXY(21, 11);
        pspDebugScreenSetTextColor(0xFFBEFF00);
        pspDebugScreenPrintf("=== NEON CYBER-SNAKE PSP ===");

        pspDebugScreenSetXY(17, 14);
        pspDebugScreenSetTextColor(0xFFFFFFFF);
        pspDebugScreenPrintf("MODE [SQUARE]: %s", portal_mode ? "PORTAL (NO WALLS)" : "ARCADE (WALLS KILL)");

        pspDebugScreenSetXY(18, 16);
        pspDebugScreenSetTextColor(0xFF88AAFF);
        pspDebugScreenPrintf("HOLD [X] OR [R] FOR TURBO BOOST");

        pspDebugScreenSetXY(20, 19);
        pspDebugScreenSetTextColor(0xFF00D7FF);
        pspDebugScreenPrintf("PRESS [START] OR [X] TO PLAY");
    } else if (state == STATE_PAUSE) {
        pspDebugScreenSetXY(26, 14);
        pspDebugScreenSetTextColor(0xFF00D7FF);
        pspDebugScreenPrintf("== PAUSED ==");
        pspDebugScreenSetXY(21, 16);
        pspDebugScreenSetTextColor(0xFFFFFFFF);
        pspDebugScreenPrintf("PRESS [START] TO RESUME");
    } else if (state == STATE_GAMEOVER) {
        pspDebugScreenSetXY(24, 12);
        pspDebugScreenSetTextColor(0xFF5533FF);
        pspDebugScreenPrintf("SYSTEM CRASHED!");
        pspDebugScreenSetXY(23, 14);
        pspDebugScreenSetTextColor(0xFFFFFFFF);
        pspDebugScreenPrintf("FINAL SCORE: %d", score);
        pspDebugScreenSetXY(19, 17);
        pspDebugScreenSetTextColor(0xFFBEFF00);
        pspDebugScreenPrintf("PRESS [START] TO REBOOT");
    }

    sceDisplayWaitVblankStart();
    sceGuSwapBuffers();
}

int main(void) {
    setup_callbacks();
    pspDebugScreenInit();
    init_gu();

    SceCtrlData pad, old_pad;
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);
    sceCtrlReadBufferPositive(&old_pad, 1);

    u64 tick_freq = sceRtcGetTickResolution();
    u64 prev_tick, curr_tick;
    sceRtcGetCurrentTick(&prev_tick);
    srand((unsigned int)prev_tick);

    reset_game();

    while (1) {
        sceRtcGetCurrentTick(&curr_tick);
        float dt = (float)(curr_tick - prev_tick) / (float)tick_freq;
        if (dt > 0.05f) dt = 0.05f;
        prev_tick = curr_tick;

        sceCtrlReadBufferPositive(&pad, 1);
        update_game
