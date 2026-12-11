#include "telemetry.h"

#include <inttypes.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "lwip/sockets.h"
#include "sysmon.h"
#include "log_task.h"
#include "demo.h"
#include "tilt_demo.h"

static const char *TAG = "telem";

typedef struct {
    int64_t t_us;
    float   roll;
    float   pitch;
} att_msg_t;

typedef struct {
    log_status_t st;
    uint32_t     seq;
} status_msg_t;

typedef struct {
    int64_t      t_us;
    ctrl_state_t cs;
    bool         armed;
    float        out[MOTOR_COUNT];
    uint32_t     seq;
} ctrl_msg_t;

/* Egyelemes "postaládák": a feldolgozó felülírja (xQueueOverwrite), a telemetria belenéz (xQueuePeek). */
static QueueHandle_t s_att_mbox;
static QueueHandle_t s_status_mbox;
static QueueHandle_t s_ctrl_mbox;

static volatile int s_sta_count; /* csatlakozott Wi-Fi kliensek száma (event handler írja) */

esp_err_t telem_init(void)
{
    s_att_mbox = xQueueCreate(1, sizeof(att_msg_t));
    s_status_mbox = xQueueCreate(1, sizeof(status_msg_t));
    s_ctrl_mbox = xQueueCreate(1, sizeof(ctrl_msg_t));
    return (s_att_mbox && s_status_mbox && s_ctrl_mbox) ? ESP_OK : ESP_ERR_NO_MEM;
}

void telem_publish_attitude(int64_t t_us, float roll_deg, float pitch_deg)
{
    if (s_att_mbox) {
        const att_msg_t m = { .t_us = t_us, .roll = roll_deg, .pitch = pitch_deg };
        xQueueOverwrite(s_att_mbox, &m);
    }
}

void telem_publish_status(const log_status_t *st)
{
    static uint32_t seq; /* csak a feldolgozó taszk hívja */
    if (s_status_mbox) {
        const status_msg_t m = { .st = *st, .seq = ++seq };
        xQueueOverwrite(s_status_mbox, &m);
    }
}

void telem_publish_ctrl(int64_t t_us, const ctrl_state_t *cs, bool armed, const float out[MOTOR_COUNT])
{
    static uint32_t seq; /* csak a feldolgozó taszk hívja */
    if (s_ctrl_mbox) {
        ctrl_msg_t m = { .t_us = t_us, .cs = *cs, .armed = armed, .seq = ++seq };
        memcpy(m.out, out, sizeof(m.out));
        xQueueOverwrite(s_ctrl_mbox, &m);
    }
}

#if CONFIG_TELEM_ENABLE

/*
 * A handler a sys_evt taszkban fut (Core 0, prio 20, a feldolgozó fölött). Itt TILOS a szinkron ESP_LOG:
 * egy sor ~10 ms-ig foglalná a CPU-t a UART-ra várva, és a feldolgozó minták elavulnának (STALE, 20. lépés).
 * Ezért minden kiírás a naplózó taszkon át megy (log_postf, nem blokkol).
 */
static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STACONNECTED) {
        const wifi_event_ap_staconnected_t *e = data;
        s_sta_count++;
        log_postf(TAG, ESP_LOG_INFO, "Wi-Fi kliens csatlakozott: " MACSTR " (összesen %d)", MAC2STR(e->mac), s_sta_count);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STADISCONNECTED) {
        const wifi_event_ap_stadisconnected_t *e = data;
        if (s_sta_count > 0) {
            s_sta_count--;
        }
        /* reason: 8 = ASSOC_LEAVE (a kliens lépett ki), 4 = inaktivitás, 15 = 4-way handshake timeout, ... */
        log_postf(TAG, ESP_LOG_WARN, "Wi-Fi kliens lecsatlakozott: " MACSTR " (összesen %d, reason %u)",
                  MAC2STR(e->mac), s_sta_count, e->reason);
    } else if (base == IP_EVENT && id == IP_EVENT_ASSIGNED_IP_TO_CLIENT) {
        const ip_event_assigned_ip_to_client_t *e = data;
        log_postf(TAG, ESP_LOG_INFO, "Kliens IP címe: " IPSTR " -> indítsd a tools/telemetry_plot.py-t", IP2STR(&e->ip));
    }
}

static esp_err_t wifi_softap_start(void)
{
    const char *pass = CONFIG_TELEM_WIFI_PASSWORD;
    if (strlen(pass) > 0 && strlen(pass) < 8) {
        ESP_LOGE(TAG, "A WPA2 jelszó legalább 8 karakter kell legyen (menuconfig)");
        return ESP_ERR_INVALID_ARG;
    }

    /* A Wi-Fi meghajtó és a hálózati réteg INFO naplója (station join/leave, ba-add/ba-del, DHCP) a wifi (prio 23)
     * és tcpip (prio 18) taszkból SZINKRON íródna ki: egy le-/újracsatlakozás 5–6 sora ~20–30 ms-ra kiszorította
     * a feldolgozót -> 2 STALE vészleállítás az 5 perces mérésben (20. lépés). WARN felett marad. */
    static const char *const quiet_tags[] = { "wifi", "wifi_init", "phy_init", "esp_netif_lwip", "esp_netif_handlers" };
    for (size_t i = 0; i < sizeof(quiet_tags) / sizeof(quiet_tags[0]); i++) {
        esp_log_level_set(quiet_tags[i], ESP_LOG_WARN);
    }

    /* A Wi-Fi (PHY kalibráció) NVS-t használ. */
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "nvs_flash_erase");
        err = nvs_flash_init();
    }
    ESP_RETURN_ON_ERROR(err, TAG, "nvs_flash_init");

    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "esp_netif_init");
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    esp_netif_create_default_wifi_ap();

    /* A Wi-Fi a hívó magon foglalja a megszakítását -> ez a taszk a Core 0-n fut. */
    const wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&cfg), TAG, "esp_wifi_init");
    ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL, NULL),
                        TAG, "wifi handler");
    ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_ASSIGNED_IP_TO_CLIENT, wifi_event_handler, NULL, NULL),
                        TAG, "ip handler");

    /* A konfigurációt ne írja flashre: flash írás alatt mindkét mag cache-e tiltva -> az IMU is megállna. */
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "set_storage");

    wifi_config_t wc = { 0 };
    strlcpy((char *)wc.ap.ssid, CONFIG_TELEM_WIFI_SSID, sizeof(wc.ap.ssid));
    wc.ap.ssid_len = strlen(CONFIG_TELEM_WIFI_SSID);
    strlcpy((char *)wc.ap.password, pass, sizeof(wc.ap.password));
    wc.ap.channel = CONFIG_TELEM_WIFI_CHANNEL;
    wc.ap.max_connection = 2;
    wc.ap.authmode = strlen(pass) ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;

    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_AP), TAG, "set_mode");
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_AP, &wc), TAG, "set_config");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "esp_wifi_start");

    ESP_LOGI(TAG, "SoftAP fut: SSID \"%s\", csatorna %d, %s, IP 192.168.4.1, UDP port %d",
             CONFIG_TELEM_WIFI_SSID, CONFIG_TELEM_WIFI_CHANNEL, strlen(pass) ? "WPA2" : "NYÍLT",
             CONFIG_TELEM_UDP_PORT);
    return ESP_OK;
}

/* Ellenőrzés: a hálózati taszkok tényleg a Core 0-hoz vannak kötve? (egyszer, induláskor) */
static void log_net_task_affinity(void)
{
    static const char *names[] = { "wifi", "tcpip", "sys_evt", "telem" };
    char line[96];
    int pos = 0;
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        TaskHandle_t h = xTaskGetHandle(names[i]);
        BaseType_t core = h ? xTaskGetCoreID(h) : -2;
        pos += snprintf(line + pos, sizeof(line) - pos, " %s=%s", names[i],
                        core == -2 ? "?" : core == tskNO_AFFINITY ? "bármely" : (core == 0 ? "0" : "1"));
    }
    ESP_LOGI(TAG, "Taszk affinitás (mag):%s", line);
}

static uint32_t s_tx_ok, s_tx_err;

static void udp_send(int sock, const struct sockaddr_in *to, const char *buf, int len)
{
    if (sendto(sock, buf, len, MSG_DONTWAIT, (const struct sockaddr *)to, sizeof(*to)) == len) {
        s_tx_ok++;
    } else {
        if (s_tx_err++ == 0) {
            ESP_LOGW(TAG, "UDP küldési hiba: errno %d (a további hibákat csak számoljuk)", errno);
        }
    }
}

static void telem_task(void *arg)
{
    if (wifi_softap_start() != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi indítása sikertelen -> telemetria nélkül futunk tovább (IMU + soros OK)");
        vTaskDelete(NULL);
    }
    log_net_task_affinity();

    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    const struct sockaddr_in local = {
        .sin_family = AF_INET,
        .sin_port = htons(CONFIG_TELEM_UDP_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    if (sock < 0 || bind(sock, (const struct sockaddr *)&local, sizeof(local)) != 0) {
        ESP_LOGE(TAG, "UDP socket hiba (errno %d) -> telemetria nélkül futunk tovább", errno);
        if (sock >= 0) {
            close(sock);
        }
        vTaskDelete(NULL);
    }

    struct sockaddr_in client = { 0 };
    bool have_client = false;
    int64_t last_hello = 0, next_report = esp_timer_get_time() + 10000000;
    uint32_t att_seq = 0, last_status_seq = 0, last_ctrl_seq = 0, last_sys_seq = 0;
    char buf[640];

    const TickType_t period = pdMS_TO_TICKS(1000 / CONFIG_TELEM_RATE_HZ);
    TickType_t wake = xTaskGetTickCount();

    for (;;) {
        vTaskDelayUntil(&wake, period);
        int64_t now = esp_timer_get_time();

        /* Feliratkozás / keepalive: bármilyen bejövő csomag küldője lesz a kliens. */
        struct sockaddr_in src;
        socklen_t slen = sizeof(src);
        int rlen;
        while ((rlen = recvfrom(sock, buf, sizeof(buf) - 1, MSG_DONTWAIT, (struct sockaddr *)&src, &slen)) > 0) {
            buf[rlen] = '\0';
            if (strncmp(buf, "STATS", 5) == 0) {
                sysmon_request(); /* parancs: azonnali CPU-statisztika (a sysmon taszk végzi, nem itt) */
            } else if (strncmp(buf, "STRESS_", 7) == 0) {
                demo_command(buf); /* bemutató mód (ha ki van kapcsolva, nem csinál semmit) */
            } else if (strncmp(buf, "TD_", 3) == 0) {
                tilt_demo_command(buf); /* tilt-demo: heartbeat / élesítés / DISARM (ha ki van kapcsolva: semmi) */
            }
            if (!have_client || src.sin_addr.s_addr != client.sin_addr.s_addr || src.sin_port != client.sin_port) {
                char ip[16];
                inet_ntoa_r(src.sin_addr, ip, sizeof(ip));
                ESP_LOGI(TAG, "UDP kliens: %s:%d -> küldés %d Hz-en", ip, ntohs(src.sin_port), CONFIG_TELEM_RATE_HZ);
            }
            client = src;
            have_client = true;
            last_hello = now;
            slen = sizeof(src);
        }
        if (have_client && (now - last_hello > TELEM_CLIENT_TIMEOUT_US || s_sta_count == 0)) {
            ESP_LOGW(TAG, "UDP kliens elveszett (nincs HELLO %d s óta / nincs Wi-Fi kliens) -> küldés szünetel",
                     TELEM_CLIENT_TIMEOUT_US / 1000000);
            have_client = false;
        }

        if (now >= next_report) {
            ESP_LOGI(TAG, "Wi-Fi kliensek %d, UDP kliens %s, elküldve %" PRIu32 ", hiba %" PRIu32,
                     s_sta_count, have_client ? "van" : "nincs", s_tx_ok, s_tx_err);
            next_report += 10000000;
        }
        if (!have_client) {
            continue;
        }

        att_msg_t a;
        if (xQueuePeek(s_att_mbox, &a, 0) == pdTRUE) {
            int len = snprintf(buf, sizeof(buf),
                               "{\"ty\":\"att\",\"seq\":%" PRIu32 ",\"t_us\":%" PRId64 ",\"roll\":%.3f,\"pitch\":%.3f}",
                               ++att_seq, a.t_us, a.roll, a.pitch);
            udp_send(sock, &client, buf, len);
        }

        status_msg_t st;
        if (xQueuePeek(s_status_mbox, &st, 0) == pdTRUE && st.seq != last_status_seq) {
            last_status_seq = st.seq;
            const imu_timing_t *t = &st.st.tm;
            int len = snprintf(buf, sizeof(buf),
                "{\"ty\":\"tim\",\"seq\":%" PRIu32 ",\"t_us\":%" PRId64 ",\"n\":%" PRIu32 ",\"late\":%" PRIu32
                ",\"T_avg\":%.2f,\"T_min\":%" PRId32 ",\"T_max\":%" PRId32
                ",\"dev_min\":%" PRId32 ",\"dev_max\":%" PRId32 ",\"dev_abs\":%.3f,\"worst\":%" PRId32
                ",\"lat_avg\":%.1f,\"lat_min\":%" PRId32 ",\"lat_max\":%" PRId32
                ",\"read_avg\":%.1f,\"read_max\":%" PRId32
                ",\"missed\":%" PRIu32 ",\"drops\":%" PRIu32 ",\"spierr\":%" PRIu32
                ",\"proc_avg\":%.2f,\"proc_max\":%.2f,\"pid_avg\":%.2f,\"pid_max\":%.2f"
                ",\"cs_max\":%.1f,\"age_max\":%.0f,\"estops\":%" PRIu32
                ",\"mode\":\"%s\",\"mode_left\":%d"
                ",\"tx_ok\":%" PRIu32 ",\"tx_err\":%" PRIu32 "}",
                st.seq, now, t->n, t->n_late, t->period_avg_us, t->period_min_us, t->period_max_us,
                t->dev_min_us, t->dev_max_us, t->dev_avg_abs_us, t->worst_abs_dev_us,
                t->lat_avg_us, t->lat_min_us, t->lat_max_us, t->read_avg_us, t->read_max_us,
                t->missed_ticks, t->queue_drops, t->spi_errors,
                st.st.proc_avg_us, st.st.proc_max_us, st.st.pid_avg_us, st.st.pid_max_us,
                st.st.ctrl_step_max_us, st.st.age_max_us, st.st.estop_count,
                demo_mode_name(), demo_remaining_s(), s_tx_ok, s_tx_err);
            udp_send(sock, &client, buf, len);
        }

        ctrl_msg_t c;
        if (xQueuePeek(s_ctrl_mbox, &c, 0) == pdTRUE && c.seq != last_ctrl_seq) {
            last_ctrl_seq = c.seq;
            const ctrl_state_t *cs = &c.cs;
            tilt_demo_status_t td;
            tilt_demo_status(&td);
            int len = snprintf(buf, sizeof(buf),
                "{\"ty\":\"ctl\",\"seq\":%" PRIu32 ",\"t_us\":%" PRId64 ",\"armed\":%d,\"estop\":\"%s\""
                ",\"estop_n\":%" PRIu32 ",\"u_roll\":%.4f,\"u_pitch\":%.4f,\"i_roll\":%.4f,\"i_pitch\":%.4f"
                ",\"m\":[%.4f,%.4f,%.4f,%.4f],\"out\":[%.4f,%.4f,%.4f,%.4f]"
                ",\"td\":\"%s\",\"td_left\":%d,\"td_d\":[%.3f,%.3f,%.3f,%.3f],\"td_msg\":\"%s\"}",
                c.seq, c.t_us, c.armed, ctrl_estop_name(cs->estop), cs->estop_count,
                cs->u_roll, cs->u_pitch, cs->i_roll, cs->i_pitch,
                cs->duty[0], cs->duty[1], cs->duty[2], cs->duty[3],
                c.out[0], c.out[1], c.out[2], c.out[3],
                td.state, td.left_s, td.duty[0], td.duty[1], td.duty[2], td.duty[3], td.msg);
            udp_send(sock, &client, buf, len);
        }

        /* CPU-statisztika (ritkán, ~10 s-onként vagy kérésre): kompakt tömbök, < 1 UDP datagram. */
        static sysmon_report_t sr;     /* statikus: ~700 B, ne a stacken legyen */
        static char sbuf[1400];
        if (sysmon_last(&sr) && sr.seq != last_sys_seq) {
            last_sys_seq = sr.seq;
            int len = snprintf(sbuf, sizeof(sbuf),
                "{\"ty\":\"sys\",\"seq\":%" PRIu32 ",\"t_us\":%" PRId64 ",\"m\":\"%s\",\"win\":%.2f,\"q_us\":%" PRIu32
                ",\"load\":[%.2f,%.2f],\"tasks\":[",
                sr.seq, sr.t_us, "light", sr.window_s, sr.query_us,
                sr.core_load[0], sr.core_load[1]);
            for (int i = 0; i < sr.n && len < (int)sizeof(sbuf) - 64; i++) {
                const sysmon_task_t *t = &sr.t[i];
                len += snprintf(sbuf + len, sizeof(sbuf) - len, "%s[\"%s\",%d,%u,%.2f,%" PRIu32 "]",
                                i ? "," : "", t->name, t->core, t->prio, t->cpu_pct, t->stack_free);
            }
            len += snprintf(sbuf + len, sizeof(sbuf) - len, "]}");
            udp_send(sock, &client, sbuf, len);
        }
    }
}

esp_err_t telem_start(void)
{
    BaseType_t ok = xTaskCreatePinnedToCore(telem_task, "telem", TELEM_TASK_STACK, NULL,
                                            TELEM_TASK_PRIO, NULL, TELEM_TASK_CORE);
    return ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

#else /* !CONFIG_TELEM_ENABLE */

esp_err_t telem_start(void)
{
    ESP_LOGI(TAG, "Telemetria kikapcsolva (CONFIG_TELEM_ENABLE=n), Wi-Fi nem indul");
    return ESP_OK;
}

#endif
