#include "imu.h"

IMU_Data_TypeDef imu_data;
uint8_t imu_chip_id = 0;      // WHO_AM_I 读取结果 (0xEA=ICM20948, 0x71=MPU9250)
uint8_t imu_chip_type = 0;   // 0=未知, 1=ICM20948, 2=MPU9250/6500
uint8_t imu_init_ok = 0;      // 初始化成功标志: 0x5A=成功, 0=失败

// ===== 软件 I2C 引脚定义 (PB10=SCL推挽, PB11=SDA开漏) =====
#define IMU_SCL_PORT    GPIOB
#define IMU_SCL_PIN     GPIO_PIN_10
#define IMU_SDA_PORT    GPIOB
#define IMU_SDA_PIN     GPIO_PIN_11

#define SCL_HIGH()      HAL_GPIO_WritePin(IMU_SCL_PORT, IMU_SCL_PIN, GPIO_PIN_SET)
#define SCL_LOW()       HAL_GPIO_WritePin(IMU_SCL_PORT, IMU_SCL_PIN, GPIO_PIN_RESET)
#define SDA_HIGH()      HAL_GPIO_WritePin(IMU_SDA_PORT, IMU_SDA_PIN, GPIO_PIN_SET)
#define SDA_LOW()       HAL_GPIO_WritePin(IMU_SDA_PORT, IMU_SDA_PIN, GPIO_PIN_RESET)
#define SDA_READ()      HAL_GPIO_ReadPin(IMU_SDA_PORT, IMU_SDA_PIN)

// ICM20948 I2C 地址
#define ICM20948_ADDR       0x68
#define ICM20948_WRITE      (ICM20948_ADDR << 1)      // 0xD0
#define ICM20948_READ       (ICM20948_ADDR << 1 | 1)  // 0xD1

// 寄存器地址 (Bank 0)
#define REG_WHO_AM_I        0x00
#define REG_PWR_MGMT_1      0x06
#define REG_PWR_MGMT_2      0x07
#define REG_ACCEL_XOUT_H    0x2D
#define REG_GYRO_XOUT_H     0x33
#define REG_BANK_SEL        0x7F

// 微秒延时 (168MHz 约 4200 cycles = 25us, 降速到 ~40kHz)
static void imu_delay(void)
{
    for (volatile uint16_t i = 0; i < 4200; i++) { __NOP(); }
}

// I2C START
static void i2c_start(void)
{
    SDA_HIGH(); imu_delay();
    SCL_HIGH(); imu_delay();
    SDA_LOW();  imu_delay();   // START 条件
    SCL_LOW();  imu_delay();
}

// I2C STOP
static void i2c_stop(void)
{
    SDA_LOW();  imu_delay();
    SCL_HIGH(); imu_delay();
    SDA_HIGH(); imu_delay();   // STOP 条件
}

// I2C 发送 1 字节, 返回 1=ACK, 0=NACK
static uint8_t i2c_send(uint8_t byte)
{
    for (uint8_t bit = 0; bit < 8; bit++)
    {
        if (byte & 0x80) SDA_HIGH();
        else             SDA_LOW();
        imu_delay();
        SCL_HIGH(); imu_delay();
        SCL_LOW();  imu_delay();
        byte <<= 1;
    }
    // 第 9 时钟: 读 ACK
    SDA_HIGH();  // 释放 SDA
    imu_delay();
    SCL_HIGH(); imu_delay();
    uint8_t ack = (SDA_READ() == GPIO_PIN_RESET) ? 1 : 0;
    SCL_LOW();  imu_delay();
    return ack;
}

// I2C 接收 1 字节, send_ack=1 发ACK, =0 发NACK
static uint8_t i2c_recv(uint8_t send_ack)
{
    uint8_t byte = 0;
    SDA_HIGH();  // 释放 SDA, 让从机驱动
    imu_delay();

    for (uint8_t bit = 0; bit < 8; bit++)
    {
        SCL_HIGH(); imu_delay();
        byte <<= 1;
        if (SDA_READ() == GPIO_PIN_SET) byte |= 0x01;
        SCL_LOW();  imu_delay();
    }
    // 第 9 时钟: 发 ACK/NACK
    if (send_ack) SDA_LOW();
    else          SDA_HIGH();
    imu_delay();
    SCL_HIGH(); imu_delay();
    SCL_LOW();  imu_delay();
    SDA_HIGH(); // 释放
    return byte;
}

// 选择寄存器 Bank (ICM20948 有 4 组)
static void imu_set_bank(uint8_t bank)
{
    i2c_start();
    i2c_send(ICM20948_WRITE);
    i2c_send(REG_BANK_SEL);
    i2c_send(bank << 4);
    i2c_stop();
}

// 写 ICM20948 寄存器
void IMU_WriteByte(uint8_t reg, uint8_t data)
{
    i2c_start();
    i2c_send(ICM20948_WRITE);
    i2c_send(reg);
    i2c_send(data);
    i2c_stop();
}

// 读 ICM20948 单个寄存器
uint8_t IMU_ReadByte(uint8_t reg)
{
    uint8_t data;
    // 先写寄存器地址
    i2c_start();
    i2c_send(ICM20948_WRITE);
    i2c_send(reg);
    // 重复 START, 转读
    i2c_start();
    i2c_send(ICM20948_READ);
    data = i2c_recv(0);  // NACK
    i2c_stop();
    return data;
}

// 连续读多个寄存器
static void imu_read_bytes(uint8_t reg, uint8_t *buf, uint8_t len)
{
    // 写起始寄存器地址
    i2c_start();
    i2c_send(ICM20948_WRITE);
    i2c_send(reg);
    // 重复 START, 连续读
    i2c_start();
    i2c_send(ICM20948_READ);
    for (uint8_t i = 0; i < len; i++)
    {
        buf[i] = i2c_recv((i < len - 1) ? 1 : 0);  // 最后 1 个发 NACK
    }
    i2c_stop();
}

// ICM20948 / MPU9250 自动检测初始化
void IMU_Init(void)
{
    // 确保 SCL/SDA 初始为高
    SCL_HIGH();
    SDA_HIGH();
    HAL_Delay(10);

    // ===== 检测传感器型号 =====
    // 先尝试 ICM20948 的 WHO_AM_I (寄存器 0x00)
    imu_chip_id = IMU_ReadByte(0x00);
    if(imu_chip_id == 0xEA) {
        imu_chip_type = 1;  // ICM20948
    } else {
        // 再尝试 MPU9250 的 WHO_AM_I (寄存器 0x75)
        imu_chip_id = IMU_ReadByte(0x75);
        if(imu_chip_id == 0x71 || imu_chip_id == 0x68) {
            imu_chip_type = 2;  // MPU9250 / MPU6050
        }
    }

    if(imu_chip_type == 1) {
        // ===== ICM20948 初始化 =====
        uint8_t val;

        // 1. 复位
        i2c_start();
        i2c_send(0xD0);
        i2c_send(0x06);
        i2c_send(0x80);
        i2c_stop();
        HAL_Delay(200);

        // 2. 唤醒: CLKSEL=PLL, SLEEP=0
        i2c_start();
        i2c_send(0xD0);
        i2c_send(0x06);
        i2c_send(0x01);
        i2c_stop();
        HAL_Delay(200);

        // 3. 关闭 I2C Master 模式 (USER_CTRL bit5=0)
        // I2C Master 会干扰主 I2C 总线
        i2c_start();
        i2c_send(0xD0);
        i2c_send(0x03);
        i2c_send(0x00);
        i2c_stop();
        HAL_Delay(10);

        // 4. 使能 accel + gyro
        i2c_start();
        i2c_send(0xD0);
        i2c_send(0x07);
        i2c_send(0x00);
        i2c_stop();
        HAL_Delay(200);  // 等待传感器稳定

        // 5. 验证: 读 PWR_MGMT_2 应该 = 0x00
        i2c_start();
        i2c_send(0xD0);
        i2c_send(0x07);
        i2c_start();
        i2c_send(0xD1);
        val = i2c_recv(0);
        i2c_stop();

        if(val == 0x00) {
            imu_init_ok = 0x5A;  // 初始化成功
        } else {
            imu_chip_type = 0;   // 初始化失败
        }
    } else if(imu_chip_type == 2) {
        // ===== MPU9250 / MPU6050 初始化 =====
        IMU_WriteByte(0x6B, 0x80);  // PWR_MGMT_1: 复位
        HAL_Delay(100);
        IMU_WriteByte(0x6B, 0x01);  // 唤醒, PLL
        HAL_Delay(10);
        IMU_WriteByte(0x6C, 0x00);  // PWR_MGMT_2: 使能 accel + gyro
        HAL_Delay(10);
        IMU_WriteByte(0x1C, 0x00);  // ACCEL_CONFIG: +-2g
        IMU_WriteByte(0x1B, 0x00);  // GYRO_CONFIG: +-250 dps
    }

    HAL_Delay(20);
}

// 读取 IMU 数据
void IMU_ReadData(void)
{
    if(imu_chip_type == 1) {
        uint8_t buf[14];

        // ICM20948: 数据寄存器从 0x2D 开始 (ACCEL_XOUT_H)
        // 布局: buf[0:1]=ax, [2:3]=ay, [4:5]=az, [6:7]=gx, [8:9]=gy, [10:11]=gz, [12:13]=temp
        imu_read_bytes(0x2D, buf, 14);
        imu_data.ax = (int16_t)((buf[0] << 8) | buf[1]);
        imu_data.ay = (int16_t)((buf[2] << 8) | buf[3]);
        imu_data.az = (int16_t)((buf[4] << 8) | buf[5]);
        imu_data.gx = (int16_t)((buf[6]  << 8) | buf[7]);
        imu_data.gy = (int16_t)((buf[8]  << 8) | buf[9]);
        imu_data.gz = (int16_t)((buf[10] << 8) | buf[11]);
    } else if(imu_chip_type == 2) {
        uint8_t buf[14];
        imu_read_bytes(0x3B, buf, 14);
        imu_data.ax = (int16_t)((buf[0] << 8) | buf[1]);
        imu_data.ay = (int16_t)((buf[2] << 8) | buf[3]);
        imu_data.az = (int16_t)((buf[4] << 8) | buf[5]);
        imu_data.gx = (int16_t)((buf[8]  << 8) | buf[9]);
        imu_data.gy = (int16_t)((buf[10] << 8) | buf[11]);
        imu_data.gz = (int16_t)((buf[12] << 8) | buf[13]);
    } else {
        imu_data.ax = imu_data.ay = imu_data.az = 0;
        imu_data.gx = imu_data.gy = imu_data.gz = 0;
    }
}

// 读 WHO_AM_I (验证通信)
uint8_t IMU_CheckID(void)
{
    return IMU_ReadByte(REG_WHO_AM_I);
}

// ===== 旧 I2C 接口兼容 (空实现) =====
void IMU_SoftI2C_Delay(void) {}
void IMU_SDA_Out(void) {}
void IMU_SDA_In(void) {}
void IMU_I2C_Start(void) {}
void IMU_I2C_Stop(void) {}
void IMU_I2C_SendByte(uint8_t data) { (void)data; }
uint8_t IMU_I2C_ReadByte(uint8_t ack) { (void)ack; return 0; }
