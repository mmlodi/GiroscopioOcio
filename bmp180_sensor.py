
###########################################
# Helper functions for BMP180 Calibration #
###########################################
import smbus
import time

bus = smbus.SMBus(1)

def readS16(addr, reg):
    high = bus.read_byte_data(addr, reg)
    low  = bus.read_byte_data(addr, reg+1)
    value = (high << 8) + low
    if value > 32767:
        value -= 65536
    return value

def readU16(addr, reg):
    high = bus.read_byte_data(addr, reg)
    low  = bus.read_byte_data(addr, reg+1)
    return (high << 8) + low

def read_bmp180_calibration(adr):
    calib = {}
    calib['AC1'] = readS16(adr, 0xAA)
    calib['AC2'] = readS16(adr, 0xAC)
    calib['AC3'] = readS16(adr, 0xAE)
    calib['AC4'] = readU16(adr, 0xB0)
    calib['AC5'] = readU16(adr, 0xB2)
    calib['AC6'] = readU16(adr, 0xB4)
    calib['B1']  = readS16(adr, 0xB6)
    calib['B2']  = readS16(adr, 0xB8)
    calib['MB']  = readS16(adr, 0xBA)
    calib['MC']  = readS16(adr, 0xBC)
    calib['MD']  = readS16(adr, 0xBE)
    return calib

def bmp180_read_raw_temp(adr):
    # Initiate temperature measurement
    bus.write_byte_data(adr, 0xF4, 0x2E)
    time.sleep(0.005)  # wait at least 4.5ms
    msb = bus.read_byte_data(adr, 0xF6)
    lsb = bus.read_byte_data(adr, 0xF7)
    return (msb << 8) + lsb

def bmp180_read_raw_pressure(adr, oss=0):
    # Initiate pressure measurement (oss: oversampling setting, 0-3)
    bus.write_byte_data(adr, 0xF4, 0x34 + (oss << 6))
    # Wait time depends on oss setting; using a conservative delay here
    time.sleep(0.005 + (0.003 * (1 << oss)))
    msb = bus.read_byte_data(adr, 0xF6)
    lsb = bus.read_byte_data(adr, 0xF7)
    xlsb = bus.read_byte_data(adr, 0xF8)
    raw = ((msb << 16) + (lsb << 8) + xlsb) >> (8 - oss)
    return raw

def bmp180_get_temperature(calib, UT):
    # Temperature compensation formula from the BMP180 datasheet
    X1 = ((UT - calib['AC6']) * calib['AC5']) >> 15
    X2 = (calib['MC'] << 11) // (X1 + calib['MD'])
    B5 = X1 + X2
    T = (B5 + 8) >> 4  # Temperature in 0.1°C
    return T / 10.0, B5

def bmp180_get_pressure(calib, B5, UP, oss=0):
    # Pressure compensation as given in the BMP180 datasheet
    B6 = B5 - 4000
    X1 = (calib['B2'] * ((B6 * B6) >> 12)) >> 11
    X2 = (calib['AC2'] * B6) >> 11
    X3 = X1 + X2
    B3 = (((calib['AC1'] * 4 + X3) << oss) + 2) >> 2
    X1 = (calib['AC3'] * B6) >> 13
    X2 = (calib['B1'] * ((B6 * B6) >> 12)) >> 16
    X3 = ((X1 + X2) + 2) >> 2
    B4 = (calib['AC4'] * (X3 + 32768)) >> 15
    B7 = (UP - B3) * (50000 >> oss)
    if B7 < 0x80000000:
        p = (B7 * 2) // B4
    else:
        p = (B7 // B4) * 2
    X1 = (p >> 8) * (p >> 8)
    X1 = (X1 * 3038) >> 16
    X2 = (-7357 * p) >> 16
    p = p + ((X1 + X2 + 3791) >> 4)
    return p  # Pressure in Pa
