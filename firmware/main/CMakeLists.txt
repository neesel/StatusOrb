file(GLOB FONT_SRCS "fonts/*.c")

idf_component_register(
    SRCS "main.c" "ble.c" "ui.c" "cover.c" "pomodoro.c" "pairing_window.c"
         "audio.c" "audio_analysis.c" "visualizer.c" "screens.c" ${FONT_SRCS}
    INCLUDE_DIRS "."
    REQUIRES bt nvs_flash esp_timer json esp_app_format esp_codec_dev esp_lcd_touch
)
