#include <avr/io.h>
#include <avr/interrupt.h>
#include <util/delay.h>
#include <stdio.h>

// ==========================================
// 1. DEFINIȚII ȘI VARIABILE GLOBALE
// ==========================================
#define NOTE_B5 2023  // ~988 Hz
#define NOTE_E6 1515  // ~1319 Hz
#define LCD_ADDR 0x27 // Adresa I2C standard pentru adaptorul LCD

typedef enum {
    AUDIO_IDLE,
    AUDIO_NOTE_1,
    AUDIO_PAUSE,
    AUDIO_NOTE_2
} AudioState;

volatile AudioState current_audio_state = AUDIO_IDLE;
volatile uint16_t audio_timer_ms = 0;
volatile uint16_t sensor_cooldown_ms = 0;
volatile uint8_t coin_detected = 0;

volatile uint8_t sensor_trigger_timer_ms = 0; // Timer pentru frecvența senzorului
volatile uint8_t time_to_trigger = 0;         // Flag pentru impulsul senzorului

uint16_t monede_total = 0; // Contorul principal
char lcd_buffer[16];       // Buffer pentru conversia numărului în text

// ==========================================
// 2. FUNCȚII COMUNICAȚIE I2C (TWI)
// ==========================================
void twi_init(void) {
    TWCR = 0;
    TWBR = 72; // Setăm bit rate pentru 100 kHz la F_CPU = 16MHz
    TWSR = 0;  // Prescaler = 1
}

void twi_start(void) {    
    TWCR = (1 << TWINT) | (1 << TWEN) | (1 << TWSTA);
    while (!(TWCR & (1 << TWINT)));
}

void twi_write(uint8_t data) {
    TWDR = data;
    TWCR = (1 << TWINT) | (1 << TWEN);
    while (!(TWCR & (1 << TWINT)));
}

void twi_stop(void) {
    TWCR = (1 << TWINT) | (1 << TWEN) | (1 << TWSTO);
}

// ==========================================
// 3. FUNCȚII CONTROL LCD 1602
// ==========================================
void lcd_send_nibble(uint8_t nibble, uint8_t rs) {
    uint8_t data = (nibble & 0xF0) | 0x08 | rs; 
    
    twi_start();
    twi_write(LCD_ADDR << 1); 
    twi_write(data | 0x04);   // Enable HIGH
    _delay_us(1);
    twi_write(data & ~0x04);  // Enable LOW
    twi_stop();
}

void lcd_send_byte(uint8_t byte, uint8_t rs) {
    lcd_send_nibble(byte & 0xF0, rs);
    lcd_send_nibble((byte << 4) & 0xF0, rs);
}

void lcd_cmd(uint8_t cmd) { 
    lcd_send_byte(cmd, 0); 
    _delay_ms(2); 
}

void lcd_char(char data) { 
    lcd_send_byte((uint8_t)data, 1); 
}

void lcd_print(const char *str) {
    while (*str) {
        lcd_char(*str++);
    }
}

void lcd_init(void) {
    _delay_ms(50); 
    
    lcd_send_nibble(0x30, 0); _delay_ms(5);
    lcd_send_nibble(0x30, 0); _delay_us(150);
    lcd_send_nibble(0x30, 0);
    lcd_send_nibble(0x20, 0); 
    
    lcd_cmd(0x28); // 4-bit mode, 2 linii, font 5x8
    lcd_cmd(0x0C); // Display ON, Cursor OFF
    lcd_cmd(0x01); // Clear display
    _delay_ms(2);
}

// ==========================================
// 4. CONFIGURARE HARDWARE (PWM & SENZOR)
// ==========================================
void init_pwm_buzzer(void) {
    DDRB |= (1 << PB1); 
    TCCR1A = (1 << WGM11) | (1 << COM1A1); 
    TCCR1B = (1 << WGM12) | (1 << WGM13);  
}

void init_audio_timer(void) {
    OCR2A = 249; // 1 ms la prescaler 64 și ceas de 16MHz
    TCCR2A = (1 << WGM21); 
    TCCR2B = (1 << CS22);  
    TIMSK2 |= (1 << OCIE2A); 
}

void init_pcint_sensor(void) {
    DDRD |= (1 << PD7);  // Trig -> Ieșire
    DDRB &= ~(1 << PB0); // Echo -> Intrare
    
    TCCR0A = 0; 
    TCCR0B = 0; 

    PCICR |= (1 << PCIE0);   
    PCMSK0 |= (1 << PCINT0); 
}

// ==========================================
// 5. LOGICĂ AUDIO (STATE MACHINE)
// ==========================================
void start_tone(uint16_t icr1_value) {
    ICR1 = icr1_value;
    OCR1A = icr1_value / 2; 
    TCCR1B |= (1 << CS11);  
}

void stop_tone(void) {
    TCCR1B &= ~(1 << CS11); 
    PORTB &= ~(1 << PB1);   
}

void trigger_mario_coin(void) {
    if (current_audio_state == AUDIO_IDLE) {
        current_audio_state = AUDIO_NOTE_1;
        audio_timer_ms = 0;
        start_tone(NOTE_B5); 
    }
}

// ==========================================
// 6. RUTINE DE TRATARE A ÎNTRERUPERILOR (ISR)
// ==========================================
ISR(TIMER2_COMPA_vect) {
    if (sensor_cooldown_ms > 0) {
        sensor_cooldown_ms--;
    }

    sensor_trigger_timer_ms++;
    if (sensor_trigger_timer_ms >= 15) {
        time_to_trigger = 1;
        sensor_trigger_timer_ms = 0;
    }

    if (current_audio_state != AUDIO_IDLE) {
        audio_timer_ms++;

        switch (current_audio_state) {
            case AUDIO_NOTE_1:
                if (audio_timer_ms >= 75) { 
                    stop_tone();
                    current_audio_state = AUDIO_PAUSE;
                    audio_timer_ms = 0;
                }
                break;
            case AUDIO_PAUSE:
                if (audio_timer_ms >= 20) { 
                    start_tone(NOTE_E6);
                    current_audio_state = AUDIO_NOTE_2;
                    audio_timer_ms = 0;
                }
                break;
            case AUDIO_NOTE_2:
                if (audio_timer_ms >= 350) { 
                    stop_tone();
                    current_audio_state = AUDIO_IDLE; 
                }
                break;
            default:
                break;
        }
    }
}

ISR(PCINT0_vect) {
    if (PINB & (1 << PB0)) {
        TCNT0 = 0;             
        TIFR0 |= (1 << TOV0); 
        TCCR0B |= (1 << CS01) | (1 << CS00); 
    } else {
        TCCR0B &= ~((1 << CS01) | (1 << CS00)); 
        
        if (!(TIFR0 & (1 << TOV0))) {
            uint16_t duration_us = TCNT0 * 4;
            uint16_t distance_cm = duration_us / 58;

            if (distance_cm <= 4 && sensor_cooldown_ms == 0) {
                coin_detected = 1; 
            }
        }
    }
}

// ==========================================
// 7. PROGRAMUL PRINCIPAL
// ==========================================
int main(void) {
    init_pwm_buzzer();
    init_audio_timer();
    init_pcint_sensor();
    twi_init();
    lcd_init();
    
    lcd_cmd(0x80); 
    lcd_print("Monede introduse");
    lcd_cmd(0xC0); 
    lcd_print("0");
    
    // Stabilizare inițială hardware pentru a evita trigger-ul fals (glitch) la pornire
    _delay_ms(200);     
    coin_detected = 0;  
    
    sei(); 

    while (1) {
        
        if (time_to_trigger) {
            PORTD &= ~(1 << PD7); 
            _delay_us(2);
            PORTD |= (1 << PD7);  
            _delay_us(10);
            PORTD &= ~(1 << PD7); 
            
            time_to_trigger = 0; 
        }

        if (coin_detected) {
            trigger_mario_coin(); 
            coin_detected = 0;
            sensor_cooldown_ms = 800; 
            
            monede_total++;
            sprintf(lcd_buffer, "%d   ", monede_total);
            
            lcd_cmd(0xC0); 
            lcd_print(lcd_buffer);
        }
    }

    return 0;
}