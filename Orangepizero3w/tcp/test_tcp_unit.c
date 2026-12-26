/*
 * test_tcp_unit.c — Host & Target C11 Unit Tests cho jsmn, sensor_diag,
 *                   HMAC-SHA256 (RFC 4231) và CE224 ABI v2 (chạy được cả ASan/UBSan).
 */
#include "ce224_ipc.h"
#include "sensor_diag.h"
#include "ce224_hmac.h"
#include "jsmn.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static void test_rfc4231_hmac(void)
{
    /* RFC 4231 Test Case 2: Key = "Jefe", Data = "what do ya want for nothing?" */
    static const uint8_t key[] = "Jefe";
    static const uint8_t msg[] = "what do ya want for nothing?";
    static const char    exp[] =
        "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843";
    uint8_t digest[CE224_SHA256_DIGEST_LEN];
    char    hex[CE224_SHA256_HEX_LEN + 1U];

    ce224_hmac_sha256(key, sizeof(key) - 1U, msg, sizeof(msg) - 1U, digest);
    ce224_bytes_to_hex(digest, sizeof(digest), hex, sizeof(hex));
    assert(ce224_ct_hex_equal(hex, exp, CE224_SHA256_HEX_LEN));

    /* Sensor canonical HMAC verification */
    {
        static const uint8_t psk[] = "ce224-secret-key";
        static const char    can[] = "esp32-01|25.50|60.00|45.00|6000";
        uint8_t              d2[CE224_SHA256_DIGEST_LEN];
        char                 h2[CE224_SHA256_HEX_LEN + 1U];
        ce224_hmac_sha256(psk, sizeof(psk) - 1U, (const uint8_t *)can, sizeof(can) - 1U, d2);
        ce224_bytes_to_hex(d2, sizeof(d2), h2, sizeof(h2));
        assert(ce224_verify_sensor_hmac(psk, sizeof(psk) - 1U, "esp32-01",
                                        25.5f, 60.0f, 45.0f, 6000, h2));
        h2[0] = (h2[0] == 'a') ? 'b' : 'a';
        assert(!ce224_verify_sensor_hmac(psk, sizeof(psk) - 1U, "esp32-01",
                                         25.5f, 60.0f, 45.0f, 6000, h2));
    }
    printf("[PASS] RFC 4231 HMAC-SHA256 + Sensor HMAC verification\n");
}

static void test_sensor_plausibility(void)
{
    ce224_sensor_sample_t s;
    ce224_diag_result_t   r;

    /* Normal */
    s.temperature = 25.5f; s.air_humidity = 60.0f; s.soil_humidity = 45.0f;
    r = ce224_validate_sensor(&s);
    assert(r.valid && r.fault_code == CE224_FAULT_NONE && r.face_state == FACE_NORMAL);

    /* Hot (>35C) */
    s.temperature = 38.5f; s.air_humidity = 48.0f; s.soil_humidity = 62.0f;
    r = ce224_validate_sensor(&s);
    assert(r.valid && r.face_state == FACE_HOT);

    /* Happy (>60% soil) */
    s.temperature = 28.0f; s.air_humidity = 65.0f; s.soil_humidity = 68.0f;
    r = ce224_validate_sensor(&s);
    assert(r.valid && r.face_state == FACE_HAPPY);

    /* Sad (<30% soil, still physically valid) */
    s.temperature = 28.0f; s.air_humidity = 65.0f; s.soil_humidity = 22.0f;
    r = ce224_validate_sensor(&s);
    assert(r.valid && r.face_state == FACE_SAD);

    /* Disconnected/open soil sensor (0.0%) -> FAULT */
    s.temperature = 28.0f; s.air_humidity = 65.0f; s.soil_humidity = 0.0f;
    r = ce224_validate_sensor(&s);
    assert(!r.valid && r.fault_code == CE224_FAULT_SOIL_OPEN && r.face_state == FACE_FAULT);

    /* Out-of-range temperature -> FAULT */
    s.temperature = 125.0f; s.air_humidity = 50.0f; s.soil_humidity = 45.0f;
    r = ce224_validate_sensor(&s);
    assert(!r.valid && r.fault_code == CE224_FAULT_TEMP_RANGE && r.face_state == FACE_FAULT);

    /* NaN -> FAULT */
    s.temperature = NAN; s.air_humidity = 50.0f; s.soil_humidity = 45.0f;
    r = ce224_validate_sensor(&s);
    assert(!r.valid && r.fault_code == CE224_FAULT_NAN_INF && r.face_state == FACE_FAULT);

    printf("[PASS] Sensor Plausibility Diagnostics (7 cases)\n");
}

static void test_jsmn_parsing(void)
{
    static const char flat[] =
        "{\"device\":\"esp32-01\",\"temperature\":25.5,\"humidity\":60,\"soil_moisture\":45,\"timestamp\":6000}";
    static const char nested[] =
        "{\"sensors\":{\"temp\":29.1,\"air_humidity\":71.5,\"soil\":33.2},\"pump\":1}";
    static const char malformed[] = "{\"temperature\": 25.5";

    jsmn_parser p;
    jsmntok_t   toks[32];
    int32_t     n;

    jsmn_init(&p);
    n = jsmn_parse(&p, flat, strlen(flat), toks, 32U);
    assert(n > 0 && toks[0].type == JSMN_OBJECT);

    jsmn_init(&p);
    n = jsmn_parse(&p, nested, strlen(nested), toks, 32U);
    assert(n > 0 && toks[0].type == JSMN_OBJECT);

    jsmn_init(&p);
    n = jsmn_parse(&p, malformed, strlen(malformed), toks, 32U);
    assert(n == JSMN_ERROR_PART);

    printf("[PASS] jsmn Zero-Alloc JSON Tokenizer (flat, nested, malformed)\n");
}

static void test_abi_and_crc(void)
{
    static const uint8_t vec[] = "123456789";
    assert(sizeof(ce224_shm_t) == 128U);
    assert(sizeof(ce224_shm_snapshot_t) == 128U);
    assert(sizeof(ce224_chart_blob_t) == 600U);
    assert(ce224_crc32(vec, sizeof(vec) - 1U) == 0xCBF43926U);
    printf("[PASS] CE224 ABI v2 (128B SHM + 600B Chart Blob + IEEE CRC32)\n");
}

int main(void)
{
    test_abi_and_crc();
    test_jsmn_parsing();
    test_sensor_plausibility();
    test_rfc4231_hmac();
    printf("ALL TCP C11 UNIT TESTS PASSED!\n");
    return 0;
}
