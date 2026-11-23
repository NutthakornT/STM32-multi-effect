/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "adc.h"
#include "dac.h"
#include "dma.h"
#include "spi.h"
#include "tim.h"
#include "usart.h"
#include "gpio.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include <stdio.h>
#include "effects.h"
#include "params.h"
#include "ui.h"
#include "input.h"
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
/* TIM6 (ADC trigger) runs at 288 kHz, TIM7 (DAC trigger) at 48 kHz, so every
 * output sample is the average of OVERSAMPLE_RATIO input samples. Keep this in
 * sync with the TIM6/TIM7 periods in CubeMX. */
#define OVERSAMPLE_RATIO  6

/* Output samples processed per DMA half-transfer. Bigger = fewer interrupts but
 * more latency (total in->out latency is about 2 blocks, ~1.3 ms at 32). */
#define BLOCK_SIZE        32

#define ADC_BUF_LEN       (2 * BLOCK_SIZE * OVERSAMPLE_RATIO)  /* double buffer */
#define DAC_BUF_LEN       (2 * BLOCK_SIZE)                     /* double buffer */
#define DAC_MIDSCALE      2048
#define OUTPUT_RATE       48000                                /* TIM7 / DAC rate */
/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/

/* USER CODE BEGIN PV */
/* Both buffers are filled/drained by circular DMA. The CPU only touches the
 * half that DMA isn't currently using (see process_block). */
static uint16_t adc_buf[ADC_BUF_LEN];
static uint16_t dac_buf[DAC_BUF_LEN];

volatile uint16_t adc_value;   /* last averaged input sample, for UART debug */
char uart_msg[48];

/* DSP load: how much of the time available per block process_block() uses.
 * Above 100% the DAC plays a half-buffer that isn't finished yet, which is
 * heard as crackling. Watch these in Live Expressions or over UART. */
volatile uint32_t dsp_cycles_peak;   /* worst-case CPU cycles for one block */
volatile uint32_t dsp_load_peak;     /* the same, as % of the block's time budget */
volatile uint32_t dsp_overruns;      /* blocks that took longer than the budget */
static uint32_t dsp_budget_cycles;
/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MPU_Config(void);
/* USER CODE BEGIN PFP */
static void process_block(const uint16_t *in, uint16_t *out);
/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */

/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */
  /* The I-cache is enabled below by CubeMX (System Core > CORTEX_M7 > CPU
   * ICache). Code runs from flash with 7 wait states, so without it the CPU
   * spends much of its time waiting for instructions. It only caches code,
   * never data, so it's safe with the DMA buffers. The D-cache must stay off
   * unless the DMA buffers are made non-cacheable. */
  /* USER CODE END 1 */

  /* MPU Configuration--------------------------------------------------------*/
  MPU_Config();

  /* Enable the CPU Cache */

  /* Enable I-Cache---------------------------------------------------------*/
  SCB_EnableICache();

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  MX_DMA_Init();
  MX_USART3_UART_Init();
  MX_ADC1_Init();
  MX_DAC_Init();
  MX_TIM6_Init();
  MX_TIM7_Init();
  MX_SPI5_Init();
  MX_TIM3_Init();
  MX_TIM1_Init();
  MX_TIM4_Init();
  MX_TIM8_Init();
  MX_TIM2_Init();
  /* USER CODE BEGIN 2 */
  /* Start the DWT cycle counter used to measure DSP load. */
  CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
  DWT->LAR = 0xC5ACCE55;   /* unlock DWT (required on Cortex-M7) */
  DWT->CYCCNT = 0;
  DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
  dsp_budget_cycles = (SystemCoreClock / OUTPUT_RATE) * BLOCK_SIZE;

  /* Load every effect parameter's default and hand it to the DSP before
   * audio starts, so the first block already uses the right settings. The
   * DSP also fades the output in over 50 ms, so power-up doesn't pop. */
  params_init();

  /* Bring up the display (black screen first, then the full layout) and the
   * encoders before audio starts. The LCD needs ~250 ms of reset delays, so
   * doing it now keeps that wait out of the audio path. */
  ui_init();
  input_init();

  /* Output silence (mid-scale) until the first processed block is ready. */
  for (int i = 0; i < DAC_BUF_LEN; i++) {
    dac_buf[i] = DAC_MIDSCALE;
  }

  HAL_ADC_Start_DMA(&hadc1, (uint32_t*)adc_buf, ADC_BUF_LEN);
  HAL_DAC_Start_DMA(&hdac, DAC_CHANNEL_1, (uint32_t*)dac_buf, DAC_BUF_LEN, DAC_ALIGN_12B_R);

  /* Start both timers from zero back-to-back so they stay phase-locked: TIM7
   * then fires exactly once per OVERSAMPLE_RATIO TIM6 ticks, which keeps the
   * ADC and DAC DMA half-transfers in step with each other. */
  __HAL_TIM_SET_COUNTER(&htim6, 0);
  __HAL_TIM_SET_COUNTER(&htim7, 0);
  HAL_TIM_Base_Start(&htim7);
  HAL_TIM_Base_Start(&htim6);
  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
	/* UI runs as often as possible; audio is all in interrupts, so a slow
	 * redraw here can never cause a glitch. */
	ui_task();

	/* Debug line over UART twice a second (no HAL_Delay, which would stall the UI) */
	static uint32_t last_print = 0;
	if (HAL_GetTick() - last_print >= 500U) {
	  last_print = HAL_GetTick();
	  int len = snprintf(uart_msg, sizeof(uart_msg), "ADC: %u  DSP peak: %lu%%  overruns: %lu\r\n",
	                     adc_value, dsp_load_peak, dsp_overruns);
	  HAL_UART_Transmit(&huart3, (uint8_t*)uart_msg, len, HAL_MAX_DELAY);
	}
  }
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Configure the main internal regulator output voltage
  */
  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSI;
  RCC_OscInitStruct.HSIState = RCC_HSI_ON;
  RCC_OscInitStruct.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSI;
  RCC_OscInitStruct.PLL.PLLM = 8;
  RCC_OscInitStruct.PLL.PLLN = 216;
  RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV2;
  RCC_OscInitStruct.PLL.PLLQ = 2;
  RCC_OscInitStruct.PLL.PLLR = 2;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Activate the Over-Drive mode
  */
  if (HAL_PWREx_EnableOverDrive() != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV4;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV2;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_7) != HAL_OK)
  {
    Error_Handler();
  }
}

/* USER CODE BEGIN 4 */
/* Averages each group of OVERSAMPLE_RATIO raw ADC samples down to one sample,
 * runs it through the effect chain and writes it to the DAC buffer.
 * in:  BLOCK_SIZE * OVERSAMPLE_RATIO raw ADC samples
 * out: BLOCK_SIZE DAC samples */
static void process_block(const uint16_t *in, uint16_t *out)
{
  uint32_t start = DWT->CYCCNT;
  float samples[BLOCK_SIZE];

  for (int i = 0; i < BLOCK_SIZE; i++) {
    uint32_t sum = 0;
    for (int j = 0; j < OVERSAMPLE_RATIO; j++) {
      sum += *in++;
    }

    /* Keep the fractional part of the average -- that extra resolution is
     * part of what oversampling buys us. */
    float avg = (float)sum * (1.0f / OVERSAMPLE_RATIO);
    adc_value = (uint16_t)avg;

    samples[i] = sample_to_float(avg);
  }

  effects_process_block(samples, BLOCK_SIZE);

  for (int i = 0; i < BLOCK_SIZE; i++) {
    out[i] = float_to_sample(samples[i]);
  }

  uint32_t cycles = DWT->CYCCNT - start;   /* unsigned math handles wraparound */
  if (cycles > dsp_cycles_peak) {
    dsp_cycles_peak = cycles;
    dsp_load_peak = (uint32_t)((uint64_t)cycles * 100 / dsp_budget_cycles);
  }
  if (cycles > dsp_budget_cycles) {
    dsp_overruns++;
  }
}

/* The ADC DMA just filled the first half of adc_buf. Because the timers are
 * phase-locked, the DAC DMA has just finished reading the first half of
 * dac_buf at the same moment and moved on to the second half, so the first
 * half is free to refill. Same logic mirrored for the second half below. */
void HAL_ADC_ConvHalfCpltCallback(ADC_HandleTypeDef *hadc)
{
  process_block(&adc_buf[0], &dac_buf[0]);
}

void HAL_ADC_ConvCpltCallback(ADC_HandleTypeDef *hadc)
{
  process_block(&adc_buf[ADC_BUF_LEN / 2], &dac_buf[DAC_BUF_LEN / 2]);
}
/* USER CODE END 4 */

 /* MPU Configuration */

void MPU_Config(void)
{
  MPU_Region_InitTypeDef MPU_InitStruct = {0};

  /* Disables the MPU */
  HAL_MPU_Disable();

  /** Initializes and configures the Region and the memory to be protected
  */
  MPU_InitStruct.Enable = MPU_REGION_ENABLE;
  MPU_InitStruct.Number = MPU_REGION_NUMBER0;
  MPU_InitStruct.BaseAddress = 0x0;
  MPU_InitStruct.Size = MPU_REGION_SIZE_4GB;
  MPU_InitStruct.SubRegionDisable = 0x87;
  MPU_InitStruct.TypeExtField = MPU_TEX_LEVEL0;
  MPU_InitStruct.AccessPermission = MPU_REGION_NO_ACCESS;
  MPU_InitStruct.DisableExec = MPU_INSTRUCTION_ACCESS_DISABLE;
  MPU_InitStruct.IsShareable = MPU_ACCESS_SHAREABLE;
  MPU_InitStruct.IsCacheable = MPU_ACCESS_NOT_CACHEABLE;
  MPU_InitStruct.IsBufferable = MPU_ACCESS_NOT_BUFFERABLE;

  HAL_MPU_ConfigRegion(&MPU_InitStruct);
  /* Enables the MPU */
  HAL_MPU_Enable(MPU_PRIVILEGED_DEFAULT);

}

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}
#ifdef USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
