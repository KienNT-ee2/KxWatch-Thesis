import serial
import csv
import time

# --- CẤU HÌNH ---
COM_PORT = 'COM3'  # Sửa lại thành cổng COM của ESP32 (ví dụ COM3, COM4, /dev/ttyUSB0...)
BAUD_RATE = 115200 # Tốc độ baud mặc định của ESP-IDF Monitor
FILE_NAME = 'health_data.csv'

def main():
    print(f"Đang kết nối tới mạch ESP32 ở cổng {COM_PORT}...")
    try:
        ser = serial.Serial(COM_PORT, BAUD_RATE, timeout=1)
    except Exception as e:
        print(f"Lỗi kết nối cổng COM: {e}")
        return

    print(f"Kết nối thành công! Bắt đầu ghi dữ liệu ra file '{FILE_NAME}'...")
    print("Bấm Ctrl+C để dừng lại.\n")

    # Mở file CSV để ghi
    with open(FILE_NAME, mode='a', newline='') as file:
        writer = csv.writer(file)
        
        # Ghi tiêu đề cột nếu file mới tinh
        # writer.writerow(['Timestamp(ms)', 'Heart_Rate(bpm)', 'SpO2(%)', 'Steps'])
        
        try:
            while True:
                if ser.in_waiting > 0:
                    line = ser.readline().decode('utf-8', errors='ignore').strip()
                    
                    # Chỉ lọc ra những dòng dữ liệu từ ESP32 mà tớ đã code
                    if line.startswith("DATA_CSV,"):
                        # Tách dòng text thành mảng dựa vào dấu phẩy
                        parts = line.split(',')
                        
                        if len(parts) == 5: # DATA_CSV, Time, HR, SpO2, Steps
                            timestamp = parts[1]
                            hr = parts[2]
                            spo2 = parts[3]
                            steps = parts[4]
                            
                            # Ghi 1 dòng vào file CSV
                            writer.writerow([timestamp, hr, spo2, steps])
                            file.flush() # Bắt buộc flush để lưu ngay vào ổ cứng
                            
                            print(f"[Đã Lưu] Time: {timestamp}ms | HR: {hr} | SpO2: {spo2} | Steps: {steps}")
                            
        except KeyboardInterrupt:
            print("\nĐã dừng thu thập dữ liệu.")
        finally:
            ser.close()

if __name__ == '__main__':
    main()
