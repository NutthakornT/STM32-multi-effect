Pin Used:
- PA3 ADC1_IN3
- PA4 DAC_OUT1
- PB0 GPIO_Output (not important)
- PB7 GPIO_Output (not important)
- PB14 GPIO_Output (not important)
- PD8 USART3_RX
- PD9 USART3_TX

Clock set to 216MHz

ADC setting:
Clock Prescaler: PCLK2 divided by 8,
Resolution: 12 bit (15 cycle),
Continuous conversion: Enable,
DMA continuous request: Enable,
in rank 1 set: channel -> 3, sampling time -> 56 cycle,
in NVIC setting: tick DMA2 stream0 global interrupt

DAC setting:
Output buffer: Enable,
Trigger: None

DMA setting:
Mode: circular,
Data width: half-word,
tick increment address for memory

TIM6 setting:
Prescaler: 0,
Period: 2249