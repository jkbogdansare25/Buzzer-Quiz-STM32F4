#include "stm32f411xe.h"
#include <stdint.h>

/* ==========================================
   1. KONFIGURASI PIN (PA0-PA3 & PB6-PB7, PB12-PB15)
   ========================================== */
#define PIN_BTN_P1     0   // PA0 -> EXTI0
#define PIN_BTN_P2     1   // PA1 -> EXTI1
#define PIN_BTN_P3     2   // PA2 -> EXTI2
#define PIN_BTN_HOST   3   // PA3 -> EXTI3 (Tombol BENAR)

#define PIN_LED_KUNING 12  // PB12 (Indikator Timer 10 detik)
#define PIN_LED_HIJAU  13  // PB13 (Jawaban BENAR)
#define PIN_LED_MERAH  14  // PB14 (Waktu Habis / SALAH)
#define PIN_BUZZER     15  // PB15 (Passive Buzzer)

#define SCL_PIN        6   // PB6 (I2C1_SCL - AF4)
#define SDA_PIN        7   // PB7 (I2C1_SDA - AF4)

/* ==========================================
   2. VARIABEL GLOBAL & STATE MACHINE
   ========================================== */
typedef enum {
    STATE_STANDBY = 0,
    STATE_ANSWERING,
    STATE_CORRECT,
    STATE_TIMEOUT
} GameState_t;

volatile GameState_t gameState = STATE_STANDBY;
volatile uint8_t pemainAktif = 0;
volatile uint32_t tim2Ticks = 0;       // Tick 1 ms dari TIM2_IRQHandler
volatile uint32_t timerMulai = 0;
volatile uint32_t lastDebounce = 0;

uint8_t lcd_addr = (0x27 << 1);        // Auto-scan 0x27 atau 0x3F
int skor[4] = {0, 0, 0, 0};

/* ==========================================
   3. CLOCK HSI 16 MHz & HARDWARE TIMER (TIM2)
   ========================================== */
void Clock_Init(void) {
    RCC->CR |= RCC_CR_HSION;
    while (!(RCC->CR & RCC_CR_HSIRDY));

    RCC->CFGR &= ~RCC_CFGR_SW;
    while (RCC->CFGR & RCC_CFGR_SWS);

    RCC->CFGR &= ~(RCC_CFGR_HPRE | RCC_CFGR_PPRE1 | RCC_CFGR_PPRE2);
    SystemCoreClock = 16000000UL;
}

void TIM2_Init(void) {
    RCC->APB1ENR |= RCC_APB1ENR_TIM2EN;
    (void)RCC->APB1ENR;

    // 16 MHz / (15 + 1) = 1 MHz (1 us per tick)
    // Auto-reload 999 -> interupsi setiap 1000 us = 1 ms
    TIM2->PSC = 15;
    TIM2->ARR = 999;
    TIM2->CNT = 0;
    TIM2->DIER |= TIM_DIER_UIE;     // Enable Update Interrupt
    TIM2->CR1  |= TIM_CR1_CEN;      // Start TIM2

    NVIC_SetPriority(TIM2_IRQn, 2);
    NVIC_EnableIRQ(TIM2_IRQn);
}

void TIM2_IRQHandler(void) {
    if (TIM2->SR & TIM_SR_UIF) {
        TIM2->SR &= ~TIM_SR_UIF;    // Clear flag interrupt
        tim2Ticks++;
    }
}

uint32_t millis(void) {
    return tim2Ticks;
}

void delay_ms(uint32_t ms) {
    uint32_t start = tim2Ticks;
    while ((uint32_t)(tim2Ticks - start) < ms);
}

void delay_us(uint32_t us) {
    uint32_t loops = 4UL * us;      // Estimasi pada HSI 16 MHz
    for (uint32_t i = 0; i < loops; i++) {
        __NOP();
    }
}

/* ==========================================
   4. FUNGSI SUARA PASSIVE BUZZER (PB15)
   ========================================== */
void playTone(uint32_t freq_hz, uint32_t duration_ms) {
    if (freq_hz == 0) {
        delay_ms(duration_ms);
        return;
    }
    uint32_t half_period_us = 500000UL / freq_hz;
    uint32_t cycles = (freq_hz * duration_ms) / 1000UL;

    for (uint32_t i = 0; i < cycles; i++) {
        GPIOB->BSRR = (1UL << PIN_BUZZER);
        delay_us(half_period_us);
        GPIOB->BSRR = (1UL << (PIN_BUZZER + 16));
        delay_us(half_period_us);
    }
}

void suaraBenar(void) {
    playTone(659, 150);
    delay_ms(30);
    playTone(1046, 350);
}

void suaraSalah(void) {
    playTone(180, 750);
}

/* ==========================================
   5. HARDWARE I2C1 (PB6 SCL, PB7 SDA - 100 kHz)
   ========================================== */
void I2C1_Init(void) {
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOBEN;
    RCC->APB1ENR |= RCC_APB1ENR_I2C1EN;
    (void)RCC->APB1ENR;

    // PB6 & PB7 -> Alternate Function (10), Open-Drain (1), Pull-Up (01)
    GPIOB->MODER   &= ~((3UL << (SCL_PIN * 2)) | (3UL << (SDA_PIN * 2)));
    GPIOB->MODER   |=  ((2UL << (SCL_PIN * 2)) | (2UL << (SDA_PIN * 2)));
    GPIOB->OTYPER  |=  ((1UL << SCL_PIN) | (1UL << SDA_PIN));
    GPIOB->OSPEEDR |=  ((3UL << (SCL_PIN * 2)) | (3UL << (SDA_PIN * 2)));
    GPIOB->PUPDR   &= ~((3UL << (SCL_PIN * 2)) | (3UL << (SDA_PIN * 2)));
    GPIOB->PUPDR   |=  ((1UL << (SCL_PIN * 2)) | (1UL << (SDA_PIN * 2)));

    // AF4 untuk I2C1 pada PB6 & PB7
    GPIOB->AFR[0] &= ~((0xFUL << 24) | (0xFUL << 28));
    GPIOB->AFR[0] |=  ((4UL << 24)   | (4UL << 28));

    // Software reset I2C1
    I2C1->CR1 |= I2C_CR1_SWRST;
    I2C1->CR1 &= ~I2C_CR1_SWRST;

    // APB1 = 16 MHz, Standard Mode 100 kHz
    I2C1->CR2   = 16;
    I2C1->CCR   = 80;
    I2C1->TRISE = 17;
    I2C1->CR1  |= I2C_CR1_PE;
}

uint8_t I2C1_WaitFlag(uint32_t flag) {
    uint32_t start = tim2Ticks;
    while (!(I2C1->SR1 & flag)) {
        if (I2C1->SR1 & I2C_SR1_AF) return 0;
        if ((uint32_t)(tim2Ticks - start) >= 20) return 0;
    }
    return 1;
}

uint8_t I2C1_CheckAddr(uint8_t addr) {
    uint32_t start = tim2Ticks;
    while (I2C1->SR2 & I2C_SR2_BUSY) {
        if ((uint32_t)(tim2Ticks - start) >= 20) return 0;
    }

    I2C1->CR1 |= I2C_CR1_START;
    if (!I2C1_WaitFlag(I2C_SR1_SB)) {
        I2C1->CR1 |= I2C_CR1_STOP;
        return 0;
    }

    I2C1->DR = addr;
    if (!I2C1_WaitFlag(I2C_SR1_ADDR)) {
        I2C1->CR1 |= I2C_CR1_STOP;
        I2C1->SR1 &= ~I2C_SR1_AF;
        return 0;
    }

    (void)I2C1->SR1;
    (void)I2C1->SR2;
    I2C1->CR1 |= I2C_CR1_STOP;
    return 1;
}

void I2C1_WriteByte(uint8_t addr, uint8_t data) {
    uint32_t start = tim2Ticks;
    while (I2C1->SR2 & I2C_SR2_BUSY) {
        if ((uint32_t)(tim2Ticks - start) >= 20) return;
    }

    I2C1->CR1 |= I2C_CR1_START;
    if (!I2C1_WaitFlag(I2C_SR1_SB)) goto i2c_err;

    I2C1->DR = addr;
    if (!I2C1_WaitFlag(I2C_SR1_ADDR)) goto i2c_err;

    (void)I2C1->SR1;
    (void)I2C1->SR2;

    if (!I2C1_WaitFlag(I2C_SR1_TXE)) goto i2c_err;
    I2C1->DR = data;

    if (!I2C1_WaitFlag(I2C_SR1_BTF)) goto i2c_err;
    I2C1->CR1 |= I2C_CR1_STOP;
    return;

i2c_err:
    I2C1->CR1 |= I2C_CR1_STOP;
    I2C1->SR1 &= ~I2C_SR1_AF;
    (void)I2C1->SR2;
}

/* ==========================================
   6. DRIVER LCD 16x2 I2C (PCF8574)
   ========================================== */
void LCD_SendNibble(uint8_t nibble, uint8_t rs) {
    uint8_t data = (nibble & 0xF0) | rs | 0x08; // 0x08 = Backlight ON
    I2C1_WriteByte(lcd_addr, data);
    delay_us(50);
    I2C1_WriteByte(lcd_addr, data | 0x04);      // EN = 1
    delay_us(50);
    I2C1_WriteByte(lcd_addr, data & ~0x04);     // EN = 0
    delay_us(50);
}

void LCD_SendByte(uint8_t val, uint8_t rs) {
    LCD_SendNibble(val & 0xF0, rs);
    LCD_SendNibble((val << 4) & 0xF0, rs);
}

void LCD_Cmd(uint8_t cmd) {
    LCD_SendByte(cmd, 0);
    if (cmd == 0x01 || cmd == 0x02) delay_ms(3);
    else delay_us(100);
}

void LCD_Char(char c) {
    LCD_SendByte((uint8_t)c, 1);
    delay_us(100);
}

void LCD_Print(const char *str) {
    while (*str) {
        LCD_Char(*str++);
    }
}

void LCD_SetCursor(uint8_t col, uint8_t row) {
    LCD_Cmd((row == 0) ? (0x80 + col) : (0xC0 + col));
}

void LCD_PrintInt(int num) {
    char buf[12];
    int i = 0;
    if (num == 0) {
        LCD_Char('0');
        return;
    }
    while (num > 0) {
        buf[i++] = (num % 10) + '0';
        num /= 10;
    }
    while (i > 0) {
        LCD_Char(buf[--i]);
    }
}

void LCD_Init(void) {
    delay_ms(100);

    if (I2C1_CheckAddr(0x27 << 1))      lcd_addr = (0x27 << 1);
    else if (I2C1_CheckAddr(0x3F << 1)) lcd_addr = (0x3F << 1);

    LCD_SendNibble(0x30, 0); delay_ms(5);
    LCD_SendNibble(0x30, 0); delay_ms(5);
    LCD_SendNibble(0x30, 0); delay_ms(2);
    LCD_SendNibble(0x20, 0); delay_ms(2);

    LCD_Cmd(0x28);
    LCD_Cmd(0x08);
    LCD_Cmd(0x01);
    LCD_Cmd(0x06);
    LCD_Cmd(0x0C);
}

/* ==========================================
   7. GPIO & EXTERNAL INTERRUPT (EXTI0-EXTI3)
   ========================================== */
void GPIO_EXTI_Init(void) {
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOAEN | RCC_AHB1ENR_GPIOBEN;
    RCC->APB2ENR |= RCC_APB2ENR_SYSCFGEN;
    (void)RCC->APB2ENR;

    // Output PB12-PB15 (LED & Buzzer)
    uint8_t outPins[] = {PIN_LED_KUNING, PIN_LED_HIJAU, PIN_LED_MERAH, PIN_BUZZER};
    for (int i = 0; i < 4; i++) {
        uint8_t p = outPins[i];
        GPIOB->MODER &= ~(3UL << (p * 2));
        GPIOB->MODER |=  (1UL << (p * 2));
    }

    // Input PA0-PA3 (Pull-down internal / Active-High)
    uint8_t inPins[] = {PIN_BTN_P1, PIN_BTN_P2, PIN_BTN_P3, PIN_BTN_HOST};
    for (int i = 0; i < 4; i++) {
        uint8_t p = inPins[i];
        GPIOA->MODER &= ~(3UL << (p * 2));
        GPIOA->PUPDR &= ~(3UL << (p * 2));
        GPIOA->PUPDR |=  (2UL << (p * 2));  // Pull-down
    }

    // Hubungkan EXTI0..EXTI3 ke Port A (nilai 0000 pada EXTICR[0])
    SYSCFG->EXTICR[0] &= ~(0xFFFFUL);

    // Unmask EXTI0..EXTI3 dan trigger Rising Edge (Active-High)
    EXTI->IMR  |= (1UL << 0) | (1UL << 1) | (1UL << 2) | (1UL << 3);
    EXTI->RTSR |= (1UL << 0) | (1UL << 1) | (1UL << 2) | (1UL << 3);
    EXTI->FTSR &= ~((1UL << 0) | (1UL << 1) | (1UL << 2) | (1UL << 3));

    // Set prioritas & aktifkan di NVIC
    NVIC_SetPriority(EXTI0_IRQn, 1);
    NVIC_SetPriority(EXTI1_IRQn, 1);
    NVIC_SetPriority(EXTI2_IRQn, 1);
    NVIC_SetPriority(EXTI3_IRQn, 0);        // Host prioritas tertinggi

    NVIC_EnableIRQ(EXTI0_IRQn);
    NVIC_EnableIRQ(EXTI1_IRQn);
    NVIC_EnableIRQ(EXTI2_IRQn);
    NVIC_EnableIRQ(EXTI3_IRQn);
}

static void HandlePlayerPress(uint8_t pemain) {
    if (gameState == STATE_STANDBY && (uint32_t)(tim2Ticks - lastDebounce) > 50) {
        lastDebounce = tim2Ticks;
        pemainAktif  = pemain;
        timerMulai   = tim2Ticks;
        gameState    = STATE_ANSWERING;
    }
}

void EXTI0_IRQHandler(void) {
    if (EXTI->PR & (1UL << 0)) {
        EXTI->PR = (1UL << 0);              // Clear pending bit
        HandlePlayerPress(1);
    }
}

void EXTI1_IRQHandler(void) {
    if (EXTI->PR & (1UL << 1)) {
        EXTI->PR = (1UL << 1);
        HandlePlayerPress(2);
    }
}

void EXTI2_IRQHandler(void) {
    if (EXTI->PR & (1UL << 2)) {
        EXTI->PR = (1UL << 2);
        HandlePlayerPress(3);
    }
}

void EXTI3_IRQHandler(void) {
    if (EXTI->PR & (1UL << 3)) {
        EXTI->PR = (1UL << 3);
        if (gameState == STATE_ANSWERING && (uint32_t)(tim2Ticks - lastDebounce) > 50) {
            lastDebounce = tim2Ticks;
            gameState = STATE_CORRECT;
        }
    }
}

/* ==========================================
   8. KONTROL TAMPILAN & LOGIKA UTAMA
   ========================================== */
void setLed(uint8_t pin, uint8_t state) {
    if (state) GPIOB->BSRR = (1UL << pin);
    else       GPIOB->BSRR = (1UL << (pin + 16));
}

void tampilStandby(void) {
    setLed(PIN_LED_KUNING, 0);
    setLed(PIN_LED_HIJAU, 0);
    setLed(PIN_LED_MERAH, 0);

    LCD_Cmd(0x01);
    LCD_SetCursor(0, 0);
    LCD_Print("SIAP REBUTAN!");
    LCD_SetCursor(0, 1);
    LCD_Print("P1:"); LCD_PrintInt(skor[1]);
    LCD_Print(" P2:"); LCD_PrintInt(skor[2]);
    LCD_Print(" P3:"); LCD_PrintInt(skor[3]);
}

int main(void) {
    Clock_Init();
    TIM2_Init();
    GPIO_EXTI_Init();
    I2C1_Init();
    LCD_Init();

    tampilStandby();

    int detikTerakhir = -1;
    uint8_t answeringShown = 0;

    while (1) {
        if (gameState == STATE_ANSWERING) {
            if (!answeringShown) {
                answeringShown = 1;
                detikTerakhir = -1;
                setLed(PIN_LED_KUNING, 1);

                uint32_t nada = (pemainAktif == 1) ? 523 :
                                (pemainAktif == 2) ? 659 : 784;
                playTone(nada, 250);

                LCD_Cmd(0x01);
                LCD_SetCursor(0, 0);
                LCD_Print("PLAYER ");
                LCD_PrintInt(pemainAktif);
                LCD_Print(" JAWAB!");
            }

            uint32_t durasi = tim2Ticks - timerMulai;
            int sisaDetik = 10 - (int)(durasi / 1000);

            if (sisaDetik != detikTerakhir && sisaDetik >= 0) {
                detikTerakhir = sisaDetik;
                LCD_SetCursor(0, 1);
                LCD_Print("Waktu: ");
                LCD_PrintInt(sisaDetik);
                LCD_Print(" dtk   ");
            }

            if (durasi < 7000) {
                setLed(PIN_LED_KUNING, 1);
            } else if (durasi < 10000) {
                setLed(PIN_LED_KUNING, ((tim2Ticks / 150) % 2));
            } else {
                gameState = STATE_TIMEOUT;
            }
        }
        else if (gameState == STATE_CORRECT) {
            setLed(PIN_LED_KUNING, 0);
            setLed(PIN_LED_HIJAU, 1);

            skor[pemainAktif]++;
            LCD_Cmd(0x01);
            LCD_SetCursor(0, 0);
            LCD_Print("PLAYER ");
            LCD_PrintInt(pemainAktif);
            LCD_Print(" BENAR!");
            LCD_SetCursor(0, 1);
            LCD_Print("POIN +1");

            suaraBenar();
            delay_ms(1500);

            answeringShown = 0;
            pemainAktif = 0;
            gameState = STATE_STANDBY;
            tampilStandby();
        }
        else if (gameState == STATE_TIMEOUT) {
            setLed(PIN_LED_KUNING, 0);
            setLed(PIN_LED_MERAH, 1);

            LCD_Cmd(0x01);
            LCD_SetCursor(0, 0);
            LCD_Print("WAKTU HABIS!");
            LCD_SetCursor(0, 1);
            LCD_Print("JAWABAN SALAH");

            suaraSalah();
            delay_ms(1500);

            answeringShown = 0;
            pemainAktif = 0;
            gameState = STATE_STANDBY;
            tampilStandby();
        }
    }
}
