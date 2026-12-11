idf_component_register(SRCS "main.c" "mpu_spi.c" "mpu6500.c" "imu_task.c" "proc_task.c" "led_task.c" "attitude.c" "telemetry.c" "motor.c" "control.c" "log_task.c" "sysmon.c" "demo.c" "tilt_demo.c" "tilt_demo_core.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES esp_driver_spi esp_driver_gpio esp_driver_gptimer esp_driver_ledc esp_timer
                                     esp_wifi esp_netif esp_event nvs_flash lwip)
