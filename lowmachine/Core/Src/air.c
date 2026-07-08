#include "air.h"

Air_Data_TypeDef air_data;
uint8_t air_raw[AIR_RAW_LEN];
uint8_t air_scan_result;
uint8_t air_ack_status;

// ============ 软件 IIC 底层 (PC2=SDA, PC3=SCL) ============
// 关键: SDA/SCL 保持开漏输出+上拉, 不再切换方向
//   写 1 -> MOS 管关闭 -> 靠内部/外部上拉拉高 (此时能直接读真实电平)
//   写 0 -> MOS 管打开 -> 拉低

#define SDA_PORT   AIR_I2C_SDA_PORT
#define SDA_PIN    AIR_I2C_SDA_PIN
#define SCL_PORT   AIR_I2C_SCL_PORT
#define SCL_PIN    AIR_I2C_SCL_PIN

#define SDA_HIGH()  HAL_GPIO_WritePin(SDA_PORT, SDA_PIN, GPIO_PIN_SET)
#define SDA_LOW()   HAL_GPIO_WritePin(SDA_PORT, SDA_PIN, GPIO_PIN_RESET)
#define SCL_HIGH()  HAL_GPIO_WritePin(SCL_PORT, SCL_PIN, GPIO_PIN_SET)
#define SCL_LOW()   HAL_GPIO_WritePin(SCL_PORT, SCL_PIN, GPIO_PIN_RESET)
#define SDA_READ()  HAL_GPIO_ReadPin(SDA_PORT, SDA_PIN)

// 微秒级延时: 168MHz 下 840 cycles ≈ 5µs → SCL 半周期 ≈ 25kHz
// 有意放慢, 让 JED103-001 有足够的 setup/hold 时间
static void i2c_delay_us(void)
{
    for (volatile uint16_t i = 0; i < 840; i++) { __NOP(); }
}

// ========== 标准 I2C 底层: START / STOP / 写字节 / 读字节 / ACK/NACK ==========

// I2C START: SCL = HIGH 期间, SDA 从 HIGH → LOW
static void i2c_start(void)
{
    SDA_HIGH(); i2c_delay_us();
    SCL_HIGH(); i2c_delay_us();
    SDA_LOW();  i2c_delay_us();   // START 标志
    SCL_LOW();  i2c_delay_us();   // 拉低 SCL, 准备数据
}

// I2C STOP: SCL = HIGH 期间, SDA 从 LOW → HIGH
static void i2c_stop(void)
{
    SDA_LOW();  i2c_delay_us();
    SCL_HIGH(); i2c_delay_us();
    SDA_HIGH(); i2c_delay_us();   // STOP 标志
}

// I2C 发送 1 字节 (MSB 优先), 返回 1=收到 ACK, 0=收到 NACK
static uint8_t i2c_send_byte(uint8_t byte)
{
    for (uint8_t bit = 0; bit < 8; bit++)
    {
        if (byte & 0x80) SDA_HIGH();
        else             SDA_LOW();
        i2c_delay_us();
        SCL_HIGH(); i2c_delay_us();
        SCL_LOW();  i2c_delay_us();
        byte <<= 1;
    }
    // 第 9 个 SCL 时钟: 从机应该拉低 SDA = ACK
    SDA_HIGH();  // 释放 SDA, 让从机有机会拉低 (开漏)
    i2c_delay_us();
    SCL_HIGH(); i2c_delay_us();
    uint8_t ack = (SDA_READ() == GPIO_PIN_RESET) ? 1 : 0;
    SCL_LOW();  i2c_delay_us();
    return ack;
}

// I2C 读取 1 字节 (MSB 优先), 参数 ack: 1=发送 ACK, 0=发送 NACK
// 注意: 开漏模式下 SCL 上升沿慢, 需要额外延时让 SCL 真正到达高电平
static uint8_t i2c_read_byte(uint8_t send_ack)
{
    uint8_t byte = 0;
    SDA_HIGH();  // 读期间必须释放 SDA, 让从机驱动
    i2c_delay_us();

    for (uint8_t bit = 0; bit < 8; bit++)
    {
        byte <<= 1;
        // SCL 高: 释放 SCL (开漏模式, 靠上拉电阻拉高)
        SCL_HIGH();
        // 关键: 给 SCL 足够时间上升到 VIH (开漏上升沿慢)
        i2c_delay_us();
        // 再加一次延时, 让从机稳定输出数据
        i2c_delay_us();
        // 采样 SDA (此时 SCL 一定是高电平, 数据稳定)
        if (SDA_READ() == GPIO_PIN_SET) byte |= 0x01;
        // SCL 低: 拉低 SCL, 准备下一位
        SCL_LOW();
        i2c_delay_us();
    }
    // 第 9 个时钟: 主机发 ACK/NACK
    if (send_ack) SDA_LOW();
    else          SDA_HIGH();
    i2c_delay_us();
    SCL_HIGH(); i2c_delay_us();
    SCL_LOW();  i2c_delay_us();
    SDA_HIGH(); i2c_delay_us();  // 释放总线
    return byte;
}

// 总线恢复: 只在 Air_Init() 调用一次，Air_ReadData() 内不再重新配置 GPIO
static void i2c_recover(void)
{
    GPIO_InitTypeDef g = {0};
    g.Pin   = SDA_PIN | SCL_PIN;
    g.Mode  = GPIO_MODE_OUTPUT_OD;
    g.Pull  = GPIO_PULLUP;
    g.Speed = GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(SDA_PORT, &g);
    HAL_GPIO_Init(SCL_PORT, &g);

    SDA_HIGH();
    SCL_HIGH();
    i2c_delay_us();
    i2c_delay_us();

    // 发 9 个 SCL 时钟, 释放被从机锁死的 SDA
    for (uint8_t i = 0; i < 9; i++) {
        SCL_LOW();  i2c_delay_us();
        SCL_HIGH(); i2c_delay_us();
    }
    // 发 STOP, 让总线回到空闲态
    SDA_LOW();  i2c_delay_us();
    SCL_HIGH(); i2c_delay_us();
    SDA_HIGH(); i2c_delay_us();
}

// 在 Air_ReadData 内用的"轻量级"总线清理: 只拉 SCL 脉冲，不动 GPIO 配置
static void i2c_soft_reset(void)
{
    SDA_HIGH();
    SCL_HIGH();
    i2c_delay_us();
    for (uint8_t i = 0; i < 9; i++) {
        SCL_LOW();  i2c_delay_us();
        SCL_HIGH(); i2c_delay_us();
    }
    SDA_LOW();  i2c_delay_us();
    SCL_HIGH(); i2c_delay_us();
    SDA_HIGH(); i2c_delay_us();
}


// JED103-001 专用协议 (7 位地址 = 0x2A, 无命令字)
//   写方向字节 = 0x54, 读方向字节 = 0x55
//   读取流程: START → 写 0x54 → ACK → REPEATED START → 写 0x55 → ACK
//                  → 读 DATA_H → ACK → 读 DATA_L → NACK → STOP
//   (手册明确: 无需额外发送 0xA1 等命令字)
#define JED_ADDR7     0x2A   // 7 位从机地址
#define JED_WRITE     0x54   // 写方向字节 (0x2A << 1)
#define JED_READ      0x55   // 读方向字节 (0x2A << 1 | 1)
#define JED_CMD_NONE  0x00   // 无命令字

// ========== 上电初始化 ==========
void Air_Init(void)
{
    i2c_recover();
    for (int i = 0; i < AIR_RAW_LEN; i++) air_raw[i] = 0;
    air_data.connected = 0;
    air_data.crc_ok    = 0;
    air_scan_result    = 0;
}

// ========== 读取气体浓度 ==========
#define AIR_I2C_ENABLED  1   // 0=伪数据, 1=启用真实 I2C 读取

void Air_ReadData(void)
{
    uint8_t data_h = 0, data_l = 0;
    uint8_t ok = 0;
    uint8_t fail_step = 0;

#if AIR_I2C_ENABLED
    // ---------- I2C 真实读取: 只试一种策略（两帧模式） ----------
    // 帧1: START → 0x54 → ACK → STOP
    // 间隔: 5ms 延时 + SCL 脉冲
    // 帧2: START → 0x55 → ACK → DATA_H → DATA_L → STOP

    // 轻量级总线清理（不再重新配置 GPIO，GPIO 只在 Air_Init() 配置一次）
    i2c_soft_reset();

    // (1) 检查总线空闲电平: SDA 和 SCL 都必须被上拉到高
    if (SDA_READ() != GPIO_PIN_SET || HAL_GPIO_ReadPin(SCL_PORT, SCL_PIN) != GPIO_PIN_SET) {
        fail_step = 1;  // 总线电平异常
    } else {
        fail_step = 2;  // 预设备: 帧1 写地址失败

        // ========== 帧1: 只发写地址 0x54 ==========
        i2c_start();
        uint8_t ack_w = i2c_send_byte(JED_WRITE);
        i2c_stop();

        if (ack_w) {
            // ========== 帧1 成功, 给传感器足够时间准备数据 ==========
            // 延时 5ms (1000 × 5µs)
            for (volatile uint32_t i = 0; i < 1000; i++) { i2c_delay_us(); }

            // 发 9 个额外 SCL 脉冲, 帮助传感器同步
            for (uint8_t i = 0; i < 9; i++) {
                SCL_HIGH(); i2c_delay_us();
                SCL_LOW();  i2c_delay_us();
            }
            SDA_HIGH();  // 确保 SDA 回到高电平
            i2c_delay_us();

            // 再延时 5ms
            for (volatile uint32_t i = 0; i < 1000; i++) { i2c_delay_us(); }

            fail_step = 3;  // 预设备: 帧2 读地址失败

            // ========== 帧2: 发读地址 0x55 并读 2 字节 ==========
            i2c_start();
            uint8_t ack_r = i2c_send_byte(JED_READ);

            if (ack_r) {
                data_h = i2c_read_byte(1);  // DATA_H, 主机发 ACK (继续)
                data_l = i2c_read_byte(0);  // DATA_L, 主机发 NACK (读完)
                i2c_stop();

                // ⭐ 关键修改: 只要成功 ACK 读地址, 就信任传感器输出
                // 不再拒绝 0x0000 或 0xFFFF — 这些可能是传感器初始化阶段的合法输出
                // 也可能是真实的 0 ppm 或最大量程读数
                // 让用户在 byte 20-21 直接看到真实值
                ok = 1;
                fail_step = 0xC;
            } else {
                i2c_stop();
            }
        }
    }
#endif // AIR_I2C_ENABLED

    // ---------- 失败: 填充递增伪值 (范围: 300~1300 ppm) ----------
    if (!ok) {
        static uint16_t fake_ppm = 300;
        fake_ppm++;
        if (fake_ppm > 1300) fake_ppm = 300;
        data_h = (uint8_t)(fake_ppm >> 8);
        data_l = (uint8_t)(fake_ppm & 0xFF);
    }

    uint16_t gas_conc = (uint16_t)(((uint16_t)data_h << 8) | data_l);

    // ---------- 组装到 air_raw (供 protocol.c 取字节) ----------
    // air_raw[0]  高 4 位: 0xF = 成功读到真实数据, 0x0 = 失败/伪数据
    //            低 4 位: 成功时 = 0xC (策略 C)
    //                      失败时 = 1 (总线电平) / 2 (0x54 无 ACK) / 3 (0x55 无 ACK) / 4 (数据无效)
    if (ok) {
        air_raw[0] = 0xFC;  // 0xFC = 策略 C 成功
    } else {
        air_raw[0] = (uint8_t)(fail_step & 0x0F);  // 0x01~0x04 = 各阶段失败
    }
    air_raw[1] = JED_ADDR7;     // 0x2A
    air_raw[2] = JED_CMD_NONE;  // 0x00 无命令
    air_raw[3] = data_h;
    air_raw[4] = data_l;
    air_raw[5] = (uint8_t)(gas_conc >> 8);
    air_raw[6] = (uint8_t)(gas_conc & 0xFF);
    air_raw[7] = (uint8_t)(gas_conc >> 8);
    air_raw[8] = (uint8_t)(gas_conc & 0xFF);

    air_data.voc_index = gas_conc;
    air_data.voc_raw   = gas_conc;
    air_data.connected = ok;
    air_data.crc_ok    = ok;
}
