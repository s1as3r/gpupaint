#include <float.h>
#include <stdlib.h>
#include <v2d/engine.h>

#include "stb_truetype.h"

#include <log.c>

#define INITIAL_WIDTH 1280
#define INITIAL_HEIGHT 840

int main(int argc, char *argv[]) {
  bace_os_state_init();
  log_set_level(LOG_TRACE);
  log_info("[paint] argc = %d", argc);
  for (i32 i = 0; i < argc; i += 1) {
    log_info("\t argv[%d] = %s", i, argv[i]);
  }
  if (!v2d_init(s("paint"), INITIAL_WIDTH, INITIAL_HEIGHT)) {
    log_error("[paint] v2d init failed");
    return EXIT_FAILURE;
  }
  log_info("[paint] created instance with width = %d, height = %d",
           INITIAL_WIDTH, INITIAL_HEIGHT);

  V2DFont font = v2d_font_load(s("C:/Windows/Fonts/times.ttf"), 16.0f);

  char fps_buf[10];

  log_info("[v2d] started main loop");
  while (!v2d_should_close()) {
    if (v2d_key_pressed(SDL_SCANCODE_V)) {
      v2d_set_vsync(!v2d_get_vsync());
      log_info("[paint] vsync: %s", v2d_get_vsync() ? "on" : "off");
    }
    f32 dt = v2d_begin_frame((Vec4f32){{0.0f, 0.0f, 0.0f, 1.0f}});
    {
      f32 fps = dt > FLT_EPSILON ? 1.0f / dt : 0;
      sprintf_s(fps_buf, array_count(fps_buf), "%.0f", fps);
      v2d_text_draw(&font, str8_cstring(fps_buf), vec_2f32(10, 10), 1.0f,
                    v2d_alpha(V2D_WHITE, 0.5f));
    }
    v2d_end_frame();
  }

  v2d_font_free(&font);
  v2d_shutdown();

  return EXIT_SUCCESS;
}
