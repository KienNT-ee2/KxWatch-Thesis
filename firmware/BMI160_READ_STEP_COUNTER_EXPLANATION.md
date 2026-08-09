# 🚶 Giải Thích Chi Tiết: `bmi160_read_step_counter()`

## Hàm Gốc (từ Bosch Sensortec)

```c
int8_t bmi160_read_step_counter(uint16_t *step_val, const struct bmi160_dev *dev)
{
    int8_t rslt;
    uint8_t data[2] = { 0, 0 };
    uint16_t msb = 0;
    uint8_t lsb = 0;

    /* Null-pointer check */
    rslt = null_ptr_check(dev);
    if (rslt != BMI160_OK)
    {
        rslt = BMI160_E_NULL_PTR;
    }
    else
    {
        rslt = bmi160_get_regs(BMI160_INT_STEP_CNT_0_ADDR, data, 2, dev);
        if (rslt == BMI160_OK)
        {
            lsb = data[0];
            msb = data[1] << 8;
            *step_val = msb | lsb;
        }
    }

    return rslt;
}
```

---

## 1️⃣ PHẦN 1: KHAI BÁO BIẾN VÀ THAM SỐ

### A. Tham Số Input/Output

```c
int8_t bmi160_read_step_counter(uint16_t *step_val, const struct bmi160_dev *dev)
                                 ↑              ↑
                              OUTPUT           INPUT
```

| Tham Số | Kiểu | Ý Nghĩa |
|---------|------|--------|
| `*step_val` | `uint16_t *` | **Con trỏ** lưu giá trị bước chân (0-65535) |
| `*dev` | `const struct bmi160_dev *` | Context BMI160 (địa chỉ I2C, read/write functions) |
| **Return** | `int8_t` | Mã lỗi (0 = OK, âm = lỗi) |

**Lưu ý:** `uint16_t *` là con trỏ → hàm ghi kết quả vào địa chỉ mà nó trỏ tới

### B. Biến Cục Bộ

```c
int8_t rslt;           // Kết quả hoạt động (0 = OK, âm = lỗi)
uint8_t data[2] = { 0, 0 };  // Array 2 bytes từ register
uint16_t msb = 0;      // Most Significant Byte (byte cao)
uint8_t lsb = 0;       // Least Significant Byte (byte thấp)
```

**Giải thích:**
- `data[2]`: Chứa 2 bytes từ register 0x78 (LSB) và 0x79 (MSB)
- `lsb`: Byte thứ 1 (bits 0-7)
- `msb`: Byte thứ 2 (bits 8-15)

---

## 2️⃣ PHẦN 2: KIỂM TRA NULL POINTER (BƯỚC 1)

### Code

```c
rslt = null_ptr_check(dev);        // Kiểm tra dev có phải NULL không
if (rslt != BMI160_OK)              // Nếu lỗi
{
    rslt = BMI160_E_NULL_PTR;       // Đặt mã lỗi "NULL pointer"
}
```

### Giải Thích

```
Trường hợp 1: dev = NULL
    ↓
null_ptr_check(dev) trả về BMI160_E_NULL_PTR (lỗi)
    ↓
rslt != BMI160_OK → TRUE
    ↓
Gán rslt = BMI160_E_NULL_PTR
    ↓
Skip phần else → return lỗi

Trường hợp 2: dev = hợp lệ
    ↓
null_ptr_check(dev) trả về BMI160_OK (0)
    ↓
rslt != BMI160_OK → FALSE
    ↓
Vào block else → Đọc data từ register
```

**Tại sao cần kiểm tra?**
- `dev` chứa con trỏ hàm I2C (read/write)
- Nếu NULL → gọi hàm sẽ crash

---

## 3️⃣ PHẦN 3: ĐỌC DỮ LIỆU TỪ REGISTER BMI160 (BƯỚC 2)

### Code

```c
rslt = bmi160_get_regs(BMI160_INT_STEP_CNT_0_ADDR, data, 2, dev);
        ↓              ↓                             ↑   ↑
     Gọi hàm      Register 0x78              2 bytes từ device
```

### Chi Tiết Hàm `bmi160_get_regs()`

```c
// Hàm này được định nghĩa trong bmi160.c
int8_t bmi160_get_regs(uint8_t reg_addr, uint8_t *data, uint16_t len, const struct bmi160_dev *dev)
{
    // Gọi callback user_i2c_read() → gửi register address lên BMI160
    rslt = dev->read(dev->id, reg_addr, data, len);
    return rslt;
}
```

### Luồng Đọc Dữ Liệu

```
┌─────────────────────────────────────────────────────────┐
│ bmi160_read_step_counter() gọi bmi160_get_regs()       │
└──────────────────┬──────────────────────────────────────┘
                   ↓
┌─────────────────────────────────────────────────────────┐
│ bmi160_get_regs() gọi callback: dev->read()            │
│ (Callback này là user_i2c_read từ bmi160_step_service.c)│
└──────────────────┬──────────────────────────────────────┘
                   ↓
┌─────────────────────────────────────────────────────────┐
│ user_i2c_read(reg_addr=0x78, data, len=2, dev_handle)  │
│ Gọi I2C transmit_receive → gửi [0x78] lên BMI160       │
└──────────────────┬──────────────────────────────────────┘
                   ↓
┌─────────────────────────────────────────────────────────┐
│ BMI160 nhận 0x78 → trả về 2 bytes step counter         │
│ data[0] = LSB (bits 0-7)                               │
│ data[1] = MSB (bits 8-15)                              │
└──────────────────┬──────────────────────────────────────┘
                   ↓
┌─────────────────────────────────────────────────────────┐
│ Kết quả trả về: rslt = BMI160_OK (hoặc lỗi)           │
│ data[] filled với 2 bytes bước chân                     │
└─────────────────────────────────────────────────────────┘
```

### Cấu Trúc Dữ Liệu BMI160 Step Counter

```
Register 0x78 (LSB): bits 0-7 của bước chân
Register 0x79 (MSB): bits 8-15 của bước chân

Ví dụ:
Người bước 1000 lần
    = 0x03E8 (hex) = 0000 0011 1110 1000 (binary)
    
Register 0x78 (LSB) = 1110 1000 = 0xE8 = 232
Register 0x79 (MSB) = 0000 0011 = 0x03 = 3

data[0] = 0xE8 = 232
data[1] = 0x03 = 3
```

---

## 4️⃣ PHẦN 4: GHÉP 2 BYTES VÀO 16-BIT (BƯỚC 3) - **CỨU NÚT CHÍNH**

### Code

```c
if (rslt == BMI160_OK)      // Nếu đọc thành công
{
    lsb = data[0];          // Byte thứ 1 (thấp)
    msb = data[1] << 8;     // Byte thứ 2 (cao) dịch sang trái 8 bit
    *step_val = msb | lsb;  // Ghép lại bằng OR
}
```

### Giải Thích Chi Tiết

#### Bước 1: Lưu LSB (Byte Thấp)

```c
lsb = data[0];  // = 0xE8 = 232

Trong bộ nhớ:
lsb: [1110 1000] (8 bits)
```

#### Bước 2: Dịch MSB Sang Trái 8 Bits

```c
msb = data[1] << 8;

data[1] = 0x03 = [0000 0011]

data[1] << 8 nghĩa là dịch sang trái 8 vị trí:
[0000 0011] << 8 = [0000 0011 0000 0000]
                    ↑ 8 bits shift
                    
msb = [0000 0011 0000 0000] = 0x0300 = 768
```

**Tại sao dịch?**
- MSB là byte cao (bits 8-15)
- Sau khi dịch, nó chiếm vị trí cao trong 16-bit word
- Ví dụ: bit 0 của MSB → bit 8 của word cuối cùng

#### Bước 3: Ghép Lại Bằng Phép OR

```c
*step_val = msb | lsb;

        msb:  [0000 0011 0000 0000] = 0x0300
    Phép OR:  ∨
        lsb:  [0000 0000 1110 1000] = 0x00E8
     ──────────────────────────────
      Kết quả: [0000 0011 1110 1000] = 0x03E8 = 1000

*step_val = 1000  ✓
```

### Hình Ảnh Quá Trình

```
┌─ Register 0x78 (LSB) ─┐
│   [1110 1000]         │ = 232
│    data[0]            │
└───────────────────────┘
         ↓ (lưu vào lsb)
         │
         ↓
    lsb = [0000 0000 1110 1000] (mở rộng thành 16-bit)

┌─ Register 0x79 (MSB) ─┐
│   [0000 0011]         │ = 3
│    data[1]            │
└───────────────────────┘
         ↓ (dịch << 8)
         │
         ↓
    msb = [0000 0011 0000 0000] (dịch sang trái 8 vị trí)

┌─ Phép OR ─┐
│ msb | lsb │
│    ∨      │
│ [0000 0011 1110 1000] = 0x03E8 = 1000
└───────────┘
    ↓
*step_val = 1000
```

---

## 5️⃣ PHẦN 5: TRƯỜNG HỢP LỖI

### Code

```c
if (rslt == BMI160_OK)
{
    // Xử lý dữ liệu
}
// Nếu rslt != BMI160_OK, không ghi vào *step_val
```

### Các Trường Hợp Lỗi

| Lỗi | Mã | Nguyên Nhân |
|-----|-----|-----------|
| `BMI160_OK` | 0 | Đọc thành công ✓ |
| `BMI160_E_NULL_PTR` | âm | dev = NULL |
| `BMI160_E_COM_FAIL` | âm | I2C communication fail |
| `BMI160_E_READ_WRITE_LENGTH_INVALID` | âm | len ≠ 2 |

**Lợi ích:** Không ghi dữ liệu hỏng vào `*step_val` nếu đọc thất bại

---

## 6️⃣ PHẦN 6: RETURN VALUE

```c
return rslt;
```

### Giá Trị Trả Về

```c
// Thành công
return 0;  // BMI160_OK

// Lỗi
return -1;  // BMI160_E_NULL_PTR (pointer lỗi)
return -2;  // BMI160_E_COM_FAIL (I2C lỗi)
// v.v...
```

---

## 7️⃣ TOÀN BỘ LUỒNG THỰC THI

```
┌──────────────────────────────────────┐
│ bmi160_read_step_counter()           │
│  ├─ Input: &step_count, &dev        │
│  └─ Output: *step_val được ghi      │
└────────┬─────────────────────────────┘
         ↓
┌──────────────────────────────────────┐
│ Bước 1: Kiểm tra dev != NULL?        │
│  ├─ YES → Tiếp tục                  │
│  └─ NO → return BMI160_E_NULL_PTR    │
└────────┬─────────────────────────────┘
         ↓
┌──────────────────────────────────────┐
│ Bước 2: Đọc 2 bytes từ register      │
│  ├─ Register 0x78 (LSB) → data[0]   │
│  ├─ Register 0x79 (MSB) → data[1]   │
│  └─ I2C communication thành công?   │
│      ├─ YES → Tiếp tục              │
│      └─ NO → return BMI160_E_COM_FAIL│
└────────┬─────────────────────────────┘
         ↓
┌──────────────────────────────────────┐
│ Bước 3: Ghép 2 bytes                 │
│  ├─ lsb = data[0] (byte thấp)        │
│  ├─ msb = data[1] << 8 (byte cao)    │
│  └─ *step_val = msb | lsb            │
└────────┬─────────────────────────────┘
         ↓
┌──────────────────────────────────────┐
│ Bước 4: Return kết quả               │
│  └─ return BMI160_OK (0)             │
└──────────────────────────────────────┘
```

---

## 8️⃣ BẢNG TÓMEƠ LOGIC

| Bước | Hành Động | Input | Output | Lỗi Có Thể |
|------|----------|-------|--------|-----------|
| 1 | Kiểm tra NULL | dev | rslt | NULL_PTR |
| 2 | Đọc I2C | 0x78, 0x79 | data[2] | COM_FAIL |
| 3 | Lưu LSB | data[0] | lsb | - |
| 4 | Dịch MSB | data[1] | msb << 8 | - |
| 5 | Ghép OR | msb, lsb | step_val | - |
| 6 | Return | BMI160_OK | 0 | - |

---

## 9️⃣ VÍ DỤ THỰC TẾ

### Ví Dụ 1: Người Bước 1000 Lần

```c
// Trên thiết bị:
// Register 0x78 = 0xE8 = 232
// Register 0x79 = 0x03 = 3

uint16_t steps = 0;
int8_t err = bmi160_read_step_counter(&steps, &gs_bmi160_dev);

// Bên trong hàm:
// data[0] = 0xE8
// data[1] = 0x03
// lsb = 0x00E8 (0000 0000 1110 1000)
// msb = 0x0300 (0000 0011 0000 0000)  [sau dịch << 8]
// steps = 0x03E8 = 1000

printf("Steps: %u\n", steps);  // Output: Steps: 1000
printf("Error: %d\n", err);     // Output: Error: 0 (OK)
```

### Ví Dụ 2: I2C Lỗi

```c
uint16_t steps = 0;
// Giả sử I2C communication fail
int8_t err = bmi160_read_step_counter(&steps, &gs_bmi160_dev);

// Bên trong hàm:
// rslt = bmi160_get_regs(...) return BMI160_E_COM_FAIL (-2)
// Không ghi vào steps (steps vẫn = 0)
// return -2

printf("Steps: %u\n", steps);  // Output: Steps: 0 (không thay đổi)
printf("Error: %d\n", err);    // Output: Error: -2 (COM_FAIL)
```

### Ví Dụ 3: NULL Pointer

```c
uint16_t steps = 0;
int8_t err = bmi160_read_step_counter(&steps, NULL);

// Bên trong hàm:
// null_ptr_check(NULL) return BMI160_E_NULL_PTR
// if (rslt != BMI160_OK) → TRUE
// rslt = BMI160_E_NULL_PTR
// Skip đọc I2C
// return BMI160_E_NULL_PTR

printf("Error: %d\n", err);  // Output: Error: -2 (NULL_PTR)
```

---

## 🔟 TÓM TẮT

| Khía Cạnh | Chi Tiết |
|-----------|---------|
| **Mục đích** | Đọc giá trị bước chân từ BMI160 (16-bit, 0-65535) |
| **Nguồn dữ liệu** | Register 0x78 (LSB) + 0x79 (MSB) |
| **Cách hoạt động** | Đọc 2 bytes → ghép lại bằng shift + OR |
| **Kiểm tra lỗi** | NULL pointer, I2C communication |
| **Đầu ra** | Kết quả (0=OK, âm=lỗi) |
| **Cách dùng** | `bmi160_read_step_counter(&step_count, &dev)` |

---

## 1️⃣1️⃣ BITWISE OPERATION CHEATSHEET

```c
// Dịch trái (Left Shift): <<
0x03 << 8  =  [0000 0011] → [0000 0011 0000 0000]  = 0x0300

// Phép OR: |
0x0300 | 0x00E8  = [0000 0011 0000 0000]
                    [0000 0000 1110 1000]
                    ───────────────────────
                    [0000 0011 1110 1000]  = 0x03E8

// Kết quả:
0x03E8 = 768 + 232 = 1000 (decimal)
```

---

