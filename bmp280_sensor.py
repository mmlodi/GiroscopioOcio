##########################################
# BMP280 Calibration and Compensation    #
##########################################
import smbus
import time

bus = smbus.SMBus(1)

def twos_complement(val, bits):
    if val & (1 << (bits - 1)):
        val -= (1 << bits)
    return val

def read_bmp280_calibration(adr):
    calib_data = bus.read_i2c_block_data(adr, 0x88, 24)
    calib = {}
    calib['dig_T1'] = calib_data[0] | (calib_data[1] << 8)
    calib['dig_T2'] = twos_complement(calib_data[2] | (calib_data[3] << 8), 16)
    calib['dig_T3'] = twos_complement(calib_data[4] | (calib_data[5] << 8), 16)
    calib['dig_P1'] = calib_data[6] | (calib_data[7] << 8)
    calib['dig_P2'] = twos_complement(calib_data[8] | (calib_data[9] << 8), 16)
    calib['dig_P3'] = twos_complement(calib_data[10] | (calib_data[11] << 8), 16)
    calib['dig_P4'] = twos_complement(calib_data[12] | (calib_data[13] << 8), 16)
    calib['dig_P5'] = twos_complement(calib_data[14] | (calib_data[15] << 8), 16)
    calib['dig_P6'] = twos_complement(calib_data[16] | (calib_data[17] << 8), 16)
    calib['dig_P7'] = twos_complement(calib_data[18] | (calib_data[19] << 8), 16)
    calib['dig_P8'] = twos_complement(calib_data[20] | (calib_data[21] << 8), 16)
    calib['dig_P9'] = twos_complement(calib_data[22] | (calib_data[23] << 8), 16)
    return calib

def init_bmp280(adr):
    # Set BMP280 to normal mode with oversampling settings for temperature and pressure.
    bus.write_byte_data(adr, 0xF4, 0x27)  # 0x27 => temp & pressure oversampling x1, normal mode
    bus.write_byte_data(adr, 0xF5, 0xA0)  # configuration: standby time & filter
    time.sleep(0.1)

def bmp280_read_raw(adr):
    # Read 6 bytes starting from register 0xF7: pressure and temperature data.
    data = bus.read_i2c_block_data(adr, 0xF7, 6)
    raw_pressure = (data[0] << 12) | (data[1] << 4) | (data[2] >> 4)
    raw_temp     = (data[3] << 12) | (data[4] << 4) | (data[5] >> 4)
    return raw_temp, raw_pressure

def bmp280_compensate_temp(adc_T, calib):
    var1 = (((adc_T >> 3) - (calib['dig_T1'] << 1)) * calib['dig_T2']) >> 11
    var2 = (((((adc_T >> 4) - calib['dig_T1']) * ((adc_T >> 4) - calib['dig_T1'])) >> 12) * calib['dig_T3']) >> 14
    t_fine = var1 + var2
    T = (t_fine * 5 + 128) >> 8  # Temperature in 0.01°C
    return T / 100.0, t_fine

def bmp280_compensate_pressure(adc_P, calib, t_fine):
    var1 = t_fine - 128000
    var2 = var1 * var1 * calib['dig_P6']
    var2 = var2 + ((var1 * calib['dig_P5']) << 17)
    var2 = var2 + (calib['dig_P4'] << 35)
    var1 = ((var1 * var1 * calib['dig_P3']) >> 8) + ((var1 * calib['dig_P2']) << 12)
    var1 = (((1 << 47) + var1) * calib['dig_P1']) >> 33
    if var1 == 0:
        return 0  # avoid division by zero
    p = 1048576 - adc_P
    p = ((p << 31) - var2) * 3125 // var1
    var1 = (calib['dig_P9'] * (p >> 13) * (p >> 13)) >> 25
    var2 = (calib['dig_P8'] * p) >> 19
    p = ((p + var1 + var2) >> 8) + (calib['dig_P7'] << 4)
    return p / 256.0  # Pressure in Pa