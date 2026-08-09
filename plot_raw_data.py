import sys
import matplotlib.pyplot as plt

def plot_log(filename):
    red_data = []
    ir_data = []
    
    print(f"Đang đọc file: {filename}...")
    try:
        with open(filename, 'r', encoding='utf-8') as f:
            for line in f:
                line = line.strip()
                if line.startswith("RAW,"):
                    parts = line.split(',')
                    if len(parts) == 3:
                        try:
                            red = int(parts[1])
                            ir = int(parts[2])
                            red_data.append(red)
                            ir_data.append(ir)
                        except ValueError:
                            pass
    except FileNotFoundError:
        print(f"Không tìm thấy file {filename}")
        return

    if not red_data:
        print("Không tìm thấy dữ liệu RAW nào trong file log. Vui lòng kiểm tra lại!")
        return
        
    print(f"Đã tìm thấy {len(red_data)} mẫu dữ liệu. Đang vẽ đồ thị...")

    # Tạo đồ thị (2 biểu đồ con trên/dưới)
    fig, (ax1, ax2) = plt.subplots(2, 1, figsize=(12, 8), sharex=True)
    
    # Đồ thị Red LED
    ax1.plot(red_data, color='red', label='Red LED (Mạch máu nông)')
    ax1.set_title('Tín hiệu quang đồ (PPG) - MAX30102')
    ax1.set_ylabel('Giá trị ADC')
    ax1.legend()
    ax1.grid(True, linestyle='--', alpha=0.6)

    # Đồ thị IR LED
    ax2.plot(ir_data, color='blue', label='IR LED (Mạch máu sâu)')
    ax2.set_xlabel('Số thứ tự mẫu (Sample Index)')
    ax2.set_ylabel('Giá trị ADC')
    ax2.legend()
    ax2.grid(True, linestyle='--', alpha=0.6)

    plt.tight_layout()
    plt.show()

if __name__ == "__main__":
    if len(sys.argv) < 2:
        print("Cách sử dụng: python plot_raw_data.py <tên_file_log.txt>")
        print("Ví dụ: python plot_raw_data.py esp32_log.txt")
    else:
        plot_log(sys.argv[1])
