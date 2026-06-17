import smbus

bus = smbus.SMBus(1)

############################################
# MPU6050 Initialization and Acceleration  #
############################################
def init_mpu6050(adr):
    # Wake up the MPU6050 (exit sleep mode)
    bus.write_byte_data(adr, 0x6B, 0)

def read_mpu6050_accel(adr):
    # Read 6 bytes starting from register 0x3B (accelerometer data)
    data = bus.read_i2c_block_data(adr, 0x3B, 6)
    ax = (data[0] << 8) | data[1]
    ay = (data[2] << 8) | data[3]
    az = (data[4] << 8) | data[5]
    # Convert to signed 16-bit values
    if ax > 32767: ax -= 65536
    if ay > 32767: ay -= 65536
    if az > 32767: az -= 65536
    return ax, ay, az

def convert_accel_to_g(raw):
    # Assuming ±2g sensitivity: scale factor is 16384 LSB/g
    return raw / 16384.0
