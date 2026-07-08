/**
 * @file    protocol.c
 * @brief   Frame packing and parsing implementation
 */
#include "protocol.h"
#include <string.h>

/* ==================== Pack ==================== */

uint8_t Protocol_PackFrame(uint8_t cmd, const uint8_t *data, uint8_t data_len, uint8_t *out_buf)
{
    uint8_t len = 1 + data_len + 1;    /* CMD + DATA + CRC */
    uint8_t crc = len ^ cmd;
    
    out_buf[0] = PROTOCOL_HEADER_0;
    out_buf[1] = PROTOCOL_HEADER_1;
    out_buf[2] = len;
    out_buf[3] = cmd;
    
    for (uint8_t i = 0; i < data_len; i++) {
        out_buf[4 + i] = data[i];
        crc ^= data[i];
    }
    
    out_buf[4 + data_len] = crc;
    
    return 4 + data_len + 1;    /* header(2) + LEN + CMD + DATA + CRC */
}

/* ==================== Parse ==================== */

typedef enum {
    IDLE,
    HEADER0,
    HEADER1,
    PAYLOAD
} ParserState_t;

void Protocol_ResetBuffer(FrameBuffer_t *fb)
{
    memset(fb, 0, sizeof(FrameBuffer_t));
}

bool Protocol_FeedByte(FrameBuffer_t *fb, uint8_t byte)
{
    static ParserState_t state = IDLE;
    static uint8_t expected_len = 0;
    
    switch (state) {
    case IDLE:
        if (byte == PROTOCOL_HEADER_0) {
            state = HEADER0;
            fb->len = 0;
            expected_len = 0;   /* reset from any previous frame */
            fb->buffer[fb->len++] = byte;
        }
        break;
        
    case HEADER0:
        if (byte == PROTOCOL_HEADER_1) {
            state = HEADER1;
            fb->buffer[fb->len++] = byte;
        } else {
            state = IDLE;    /* invalid, restart */
        }
        break;
        
    case HEADER1:
        /* LEN field */
        fb->buffer[fb->len++] = byte;
        if (byte >= 3 && byte <= PROTOCOL_MAX_PAYLOAD) {
            expected_len = byte;   /* Total: CMD + DATA + CRC */
            state = PAYLOAD;
        } else {
            state = IDLE;    /* invalid length */
        }
        break;
        
    case PAYLOAD:
        fb->buffer[fb->len++] = byte;
        if (fb->len >= (uint16_t)(3 + expected_len)) {
            /* Complete frame received, now validate */
            uint8_t frame_len = 3 + expected_len;
            uint8_t calc_crc = fb->buffer[2] ^ fb->buffer[3];  /* LEN ^ CMD */
            for (uint8_t i = 4; i < frame_len - 1; i++) {
                calc_crc ^= fb->buffer[i];
            }
            
            bool valid = (calc_crc == fb->buffer[frame_len - 1]);
            state = IDLE;   /* Reset for next frame */
            return valid;
        }
        break;
    }
    
    return false;
}

uint8_t Protocol_GetCmd(const FrameBuffer_t *fb)
{
    return fb->buffer[3];
}

const uint8_t* Protocol_GetData(const FrameBuffer_t *fb)
{
    return &fb->buffer[4];
}

uint8_t Protocol_GetDataLen(const FrameBuffer_t *fb)
{
    return fb->buffer[2] - 2;   /* LEN - CMD - CRC */
}
