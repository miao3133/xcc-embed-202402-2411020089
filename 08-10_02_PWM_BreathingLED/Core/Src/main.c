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
/*==============================================================================
  * 实验四：PWM 调光与按键控制呼吸灯
  * 目标板：STM32F407ZET6
  *   L7  -> PF6 -> TIM10_CH1 (AF3)，低电平点亮
  *   K1  -> PE0，上拉输入，按下为低，下降沿触发 EXTI0
  * 时基：TIM6 更新中断 1 ms（APB1 定时器时钟 84 MHz，PSC=83，ARR=999）
  * PWM ：TIM10_CH1 10 kHz（APB2 定时器时钟 168 MHz，PSC=20，ARR=799），
  *       向上计数 + PWM Mode 1 + 低电平有效，CCR1 预装载
  * 灯效：mode0 常亮(mode0 上电默认) / mode1 闪烁(500 ms 翻转) / mode2 呼吸(2 s 或 4 s)
  * 按键：单次按下只切换一次模式，按住不放不重复触发
  * 分工：EXTI 回调只置“有候选边沿”标志；TIM6 回调只累加 1 ms 时间计数；
  *       主循环负责取事件、消抖、切换模式、按时间条件更新 CCR1；
  *       PWM 由 TIM10 硬件持续输出，主循环不做任何 GPIO 翻转或延时等待。
  *============================================================================*/
/* Includes ------------------------------------------------------------------*/
#include "main.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */

/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */
/* 三种灯效：0 = 常亮，1 = 闪烁，2 = 呼吸 */
typedef enum
{
  APP_MODE_STEADY = 0,
  APP_MODE_BLINK  = 1,
  APP_MODE_BREATH = 2
} AppMode_t;
/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
/* ===== 应用参数：改这里即可复现不同版本 ===== */
#define APP_TICK_MS              1U     /* TIM6 更新周期 = 1 ms (PSC=83, ARR=999, 84 MHz) */
#define PWM_MAX_CCR              800U   /* CCR1 上限 = ARR+1 = 800，对应 100% 有效低电平 */
#define BREATH_UPDATE_MS         5U     /* 呼吸模式下 CCR1 的更新间隔 = 5 ms */
#define BLINK_TOGGLE_MS          500U   /* 闪烁模式下 CCR1 的翻转间隔 = 500 ms（完整周期 1 s） */
#define KEY_DEBOUNCE_SAMPLES     20U    /* 连续采样次数（1 次/ms）-> 约 20 ms 消抖 */
/* 边沿兜底确认窗口（ms）：0 = 关闭，只用 20 ms 连续低电平确认。
 * 本板 K1 经矩阵键盘与 P8 跳线接地，实测低电平脉冲可能短于 20 ms，
 * 因此保留一条"边沿 + 50 ms"的兜底路径，短脉冲也能确认一次按下。 */
#define KEY_EDGE_FALLBACK_MS     50U

/* 呼吸速度版本选择：
 *   0 = 2 s 基础版：每 5 ms 更新一次，每次变化 ±4 -> 800/4 = 200 步，
 *                   单程 200 x 5 ms = 1000 ms，完整呼吸周期约 2 s；
 *   1 = 4 s 验证版：每 5 ms 更新一次，每次变化 ±2 -> 800/2 = 400 步，
 *                   单程 400 x 5 ms = 2000 ms，完整呼吸周期约 4 s。
 * 两个版本 PWM 频率都保持 10 kHz、CCR1 范围都保持 0..800、TIM6 节拍都保持 1 ms，
 * 只改“每次变化步长”这一个参数，不改时基也不改 PWM 频率。 */
#define BREATH_SLOW_VARIANT      0

#if (BREATH_SLOW_VARIANT == 0)
#define BREATH_STEP              4U     /* 2 s 基础版：每次 ±4 */
#else
#define BREATH_STEP              2U     /* 4 s 验证版：每次 ±2 */
#endif

/* 任务 1“固定占空比调光”测试开关：
 *   1 = 主循环每 2 s 依次输出 CCR1 = 0 -> 200 -> 400 -> 800 循环，暂时停用灯效与按键；
 *   0 = 正常三模式灯效（提交/演示用默认值，测完任务 1 后恢复为 0） */
#define DUTY_TEST_MODE           0
/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/
TIM_HandleTypeDef htim10;
TIM_HandleTypeDef htim6;

/* USER CODE BEGIN PV */
volatile uint32_t app_ms   = 0U;   /* TIM6 更新回调累加的应用时间计数，单位 ms */
volatile uint8_t  key_edge = 0U;   /* EXTI 回调只置位：PE0 出现候选下降沿 */

static AppMode_t app_mode    = APP_MODE_STEADY; /* 当前灯效模式，上电默认常亮 */
static uint16_t  duty_ccr    = PWM_MAX_CCR;     /* 当前写进 TIM10->CCR1 的值 */
static uint8_t   breath_dir  = 1U;              /* 呼吸方向：1 = 变亮，0 = 变暗 */
static uint8_t   blink_on    = 1U;              /* 闪烁模式当前是否点亮 */
static uint32_t  effect_tick = 0U;              /* 灯效计时基准（应用计数，ms） */

static uint8_t   key_locked      = 0U;  /* 1 = 本次按下已确认，等待释放 */
static uint8_t   key_armed       = 0U;  /* 1 = 收到候选边沿，正在确认按下 */
static uint8_t   key_press_cnt   = 0U;  /* 连续低电平采样计数 */
static uint8_t   key_release_cnt = 0U;  /* 连续高电平采样计数 */
static uint32_t  srv_last        = 0U;  /* 上次 1 ms 服务对应的应用计数 */
static uint32_t  key_edge_ms     = 0U;  /* 最近一次候选边沿对应的应用时刻 */
/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_TIM10_Init(void);
static void MX_TIM6_Init(void);
/* USER CODE BEGIN PFP */
static void     App_SetDuty(uint16_t ccr);
static void     App_EnterMode(AppMode_t mode);
static void     App_ToggleMode(void);
static uint8_t  App_TakeKeyEdge(void);
static void     App_Service1ms(void);
static void     App_EffectUpdate(void);
static void     App_Init(void);
#if (DUTY_TEST_MODE != 0)
static void     App_DutyTestUpdate(void);
#endif
/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */
/* 把有效低电平占空比对应的比较值写进 TIM10_CH1。
 * CCR1 = 800 -> 输出恒低 -> LED 最亮；CCR1 = 0 -> 输出恒高 -> LED 熄灭。
 * CCR1 已开启预装载，新值在下一个更新事件（10 kHz，即 100 us 后）生效，不会切断当前脉冲。 */
static void App_SetDuty(uint16_t ccr)
{
  __HAL_TIM_SET_COMPARE(&htim10, TIM_CHANNEL_1, (uint32_t)ccr);
  duty_ccr = ccr;
}

/* 进入某个灯效：统一重置亮度、方向和计时基准，避免切换瞬间跳变或残留旧节奏 */
static void App_EnterMode(AppMode_t mode)
{
  app_mode    = mode;
  effect_tick = app_ms;

  switch (mode)
  {
    case APP_MODE_STEADY:
      /* 常亮：CCR1 保持 800，有效低电平 100% */
      App_SetDuty(PWM_MAX_CCR);
      break;

    case APP_MODE_BLINK:
      /* 闪烁：从“亮”开始，500 ms 后翻到“灭” */
      blink_on = 1U;
      App_SetDuty(PWM_MAX_CCR);
      break;

    case APP_MODE_BREATH:
      /* 呼吸：从最暗开始向上，方向重置为变亮 */
      breath_dir = 1U;
      App_SetDuty(0U);
      break;

    default:
      App_SetDuty(PWM_MAX_CCR);
      break;
  }
}

/* 模式循环：0 -> 1 -> 2 -> 0 */
static void App_ToggleMode(void)
{
  AppMode_t next = (AppMode_t)(((uint32_t)app_mode + 1U) % 3U);
  App_EnterMode(next);
}

/* 短临界区：保存 PRIMASK -> 关闭可屏蔽中断 -> 取走并清零共享标志 -> 恢复原 PRIMASK。
 * volatile 只保证每次都从内存读写，并不保证“读 + 清零”这两步不被打断，
 * 所以这里必须关中断，否则中断恰好在两条指令之间置位时事件会被漏掉。 */
static uint8_t App_TakeKeyEdge(void)
{
  uint32_t primask = __get_PRIMASK();
  uint8_t  edge;

  __disable_irq();
  edge     = key_edge;
  key_edge = 0U;
  __set_PRIMASK(primask);

  return edge;
}

/* 1 ms 服务槽：取走候选边沿，做软件消抖，确认按下后切换模式 */
static void App_Service1ms(void)
{
  uint8_t down;

  if (App_TakeKeyEdge() != 0U)
  {
    /* 只有未处于“按住已确认”状态时，候选边沿才有意义 */
    if (key_locked == 0U)
    {
      key_armed     = 1U;
      key_press_cnt = 0U;
      key_edge_ms   = app_ms;
    }
  }

  /* 采样当前电平：低电平表示按键被按下 */
  down = (HAL_GPIO_ReadPin(KEY_GPIO_Port, KEY_Pin) == GPIO_PIN_RESET) ? 1U : 0U;

  if (key_locked != 0U)
  {
    /* 已确认按下：必须连续约 20 ms 高电平才解锁，因此按住不放不会重复切换 */
    if (down != 0U)
    {
      key_release_cnt = 0U;
    }
    else
    {
      key_release_cnt++;
      if (key_release_cnt >= KEY_DEBOUNCE_SAMPLES)
      {
        key_release_cnt = 0U;
        key_locked      = 0U;
        key_armed       = 0U;   /* 等下一次下降沿重新武装 */
      }
    }
  }
  else if (key_armed != 0U)
  {
    /* 连续约 20 ms 低电平才确认一次按下；抖动期间只清零计数，不立刻放弃 */
    if (down != 0U)
    {
      key_press_cnt++;
      if (key_press_cnt >= KEY_DEBOUNCE_SAMPLES)
      {
        key_press_cnt   = 0U;
        key_armed       = 0U;
        key_locked      = 1U;
        key_release_cnt = 0U;
        App_ToggleMode();
      }
    }
    else
    {
      key_press_cnt = 0U;
    }

#if (KEY_EDGE_FALLBACK_MS > 0)
    /* 兜底：边沿之后该窗口内仍未凑满 20 ms 连续低电平，也确认一次按下。
     * 只对“已经捕获到下降沿”的情况生效，因此噪声毛刺仍会被 50 ms 窗口过滤掉。 */
    if ((key_armed != 0U) && ((uint32_t)(app_ms - key_edge_ms) >= KEY_EDGE_FALLBACK_MS))
    {
      key_armed       = 0U;
      key_locked      = 1U;
      key_press_cnt   = 0U;
      key_release_cnt = 0U;
      App_ToggleMode();
    }
#endif
  }
}

/* 按当前模式和时间差更新 CCR1；全部非阻塞，只改比较值，PWM 波形由 TIM10 硬件保持 */
static void App_EffectUpdate(void)
{
  uint32_t now = app_ms;

  switch (app_mode)
  {
    case APP_MODE_STEADY:
      /* 常亮：CCR1 已经在进入模式时设为 800，这里不需要任何动作 */
      break;

    case APP_MODE_BLINK:
      /* 每 500 ms 在 CCR1 = 800 与 0 之间翻转，完整周期约 1 s */
      while ((uint32_t)(now - effect_tick) >= BLINK_TOGGLE_MS)
      {
        effect_tick += BLINK_TOGGLE_MS;
        blink_on = (blink_on != 0U) ? 0U : 1U;
        App_SetDuty((blink_on != 0U) ? PWM_MAX_CCR : 0U);
      }
      break;

    case APP_MODE_BREATH:
      /* 每 5 ms 更新一次 CCR1，每次 ±BREATH_STEP，在 0..800 之间往返 */
      while ((uint32_t)(now - effect_tick) >= BREATH_UPDATE_MS)
      {
        int32_t next;

        effect_tick += BREATH_UPDATE_MS;
        next = (int32_t)duty_ccr +
               ((breath_dir != 0U) ? (int32_t)BREATH_STEP : -(int32_t)BREATH_STEP);

        if (next >= (int32_t)PWM_MAX_CCR)
        {
          next       = (int32_t)PWM_MAX_CCR;
          breath_dir = 0U;                 /* 到最亮后转为变暗 */
        }
        else if (next <= 0)
        {
          next       = 0;
          breath_dir = 1U;                 /* 到最暗后转为变亮 */
        }

        App_SetDuty((uint16_t)next);
      }
      break;

    default:
      break;
  }
}

#if (DUTY_TEST_MODE != 0)
/* 任务 1：固定占空比调光测试，每 2 s 换一档，循环输出 0 / 200 / 400 / 800 */
static void App_DutyTestUpdate(void)
{
  static const uint16_t step_table[4] = {0U, 200U, 400U, 800U};
  static uint8_t        step_index   = 0U;

  if ((uint32_t)(app_ms - effect_tick) >= 2000U)
  {
    effect_tick += 2000U;
    step_index   = (uint8_t)((step_index + 1U) % 4U);
    App_SetDuty(step_table[step_index]);
  }
}
#endif

/* 上电初始化：先按“常亮”写 CCR1，再启动 PWM 硬件输出和 1 ms 应用节拍 */
static void App_Init(void)
{
  app_mode    = APP_MODE_STEADY;
  breath_dir  = 1U;
  blink_on    = 1U;
  effect_tick = app_ms;
  srv_last    = app_ms;
  App_SetDuty(PWM_MAX_CCR);      /* 上电默认常亮 */

  if (HAL_TIM_PWM_Start(&htim10, TIM_CHANNEL_1) != HAL_OK)
  {
    Error_Handler();             /* TIM10_CH1 硬件 PWM 输出启动 */
  }

  if (HAL_TIM_Base_Start_IT(&htim6) != HAL_OK)
  {
    Error_Handler();             /* TIM6 1 ms 更新中断 */
  }
}
/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */

  /* USER CODE END 1 */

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
  MX_TIM10_Init();
  MX_TIM6_Init();
  /* USER CODE BEGIN 2 */
  App_Init();
  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
#if (DUTY_TEST_MODE == 0)
    uint32_t now = app_ms;

    /* ---- 1 ms 服务槽：逐拍补齐，按键采样与消抖 ---- */
    while (srv_last != now)
    {
      srv_last++;
      App_Service1ms();
    }

    /* ---- 灯效更新：只在达到时间条件时改 CCR1，不阻塞 ---- */
    App_EffectUpdate();
#else
    /* 任务 1 测试：停用灯效与按键，只按 2 s 一档循环固定占空比 */
    srv_last = app_ms;
    App_DutyTestUpdate();
#endif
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
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE;
  RCC_OscInitStruct.HSEState = RCC_HSE_ON;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
  RCC_OscInitStruct.PLL.PLLM = 4;
  RCC_OscInitStruct.PLL.PLLN = 168;
  RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV2;
  RCC_OscInitStruct.PLL.PLLQ = 4;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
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

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_5) != HAL_OK)
  {
    Error_Handler();
  }
}

/**
  * @brief TIM10 Initialization Function
  * @param None
  * @retval None
  * @note  TIM10 挂在 APB2 上：APB2 定时器时钟 = 168 MHz，
  *        168 MHz / (20+1) = 8 MHz，8 MHz / (799+1) = 10 kHz。
  */
static void MX_TIM10_Init(void)
{

  /* USER CODE BEGIN TIM10_Init 0 */

  /* USER CODE END TIM10_Init 0 */

  TIM_OC_InitTypeDef sConfigOC = {0};

  /* USER CODE BEGIN TIM10_Init 1 */

  /* USER CODE END TIM10_Init 1 */
  htim10.Instance = TIM10;
  htim10.Init.Prescaler = 20;
  htim10.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim10.Init.Period = 799;
  htim10.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
  htim10.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
  /* 注意：这里只能调用 HAL_TIM_PWM_Init，不能先调用 HAL_TIM_Base_Init。
   * HAL 的 MspInit 只在 htim->State == HAL_TIM_STATE_RESET 时才会被执行，
   * 先 Base_Init 会把 State 置成 READY，随后 PWM_Init 就跳过 HAL_TIM_PWM_MspInit，
   * 结果是 TIM10 的时钟没使能、PF6 也没配成 AF3，PWM 根本不会输出（LED 全灭）。 */
  if (HAL_TIM_PWM_Init(&htim10) != HAL_OK)
  {
    Error_Handler();
  }
  sConfigOC.OCMode = TIM_OCMODE_PWM1;
  sConfigOC.Pulse = 0;
  sConfigOC.OCPolarity = TIM_OCPOLARITY_LOW;
  sConfigOC.OCFastMode = TIM_OCFAST_DISABLE;
  if (HAL_TIM_PWM_ConfigChannel(&htim10, &sConfigOC, TIM_CHANNEL_1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN TIM10_Init 2 */
  /* HAL_TIM_PWM_ConfigChannel 在 PWM 模式下已经把 CCR1 预装载（OC1PE）置 1，
     因此主循环改比较值时不会切断正在输出的脉冲 */
  /* USER CODE END TIM10_Init 2 */

}

/**
  * @brief TIM6 Initialization Function
  * @param None
  * @retval None
  */
static void MX_TIM6_Init(void)
{

  /* USER CODE BEGIN TIM6_Init 0 */

  /* USER CODE END TIM6_Init 0 */

  TIM_MasterConfigTypeDef sMasterConfig = {0};

  /* USER CODE BEGIN TIM6_Init 1 */

  /* USER CODE END TIM6_Init 1 */
  htim6.Instance = TIM6;
  htim6.Init.Prescaler = 83;
  htim6.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim6.Init.Period = 999;
  htim6.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
  if (HAL_TIM_Base_Init(&htim6) != HAL_OK)
  {
    Error_Handler();
  }
  sMasterConfig.MasterOutputTrigger = TIM_TRGO_RESET;
  sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim6, &sMasterConfig) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN TIM6_Init 2 */

  /* USER CODE END TIM6_Init 2 */

}

/**
  * @brief GPIO Initialization Function
  * @param None
  * @retval None
  */
static void MX_GPIO_Init(void)
{
  GPIO_InitTypeDef GPIO_InitStruct = {0};
/* USER CODE BEGIN MX_GPIO_Init_1 */
/* USER CODE END MX_GPIO_Init_1 */

  /* GPIO Ports Clock Enable */
  __HAL_RCC_GPIOF_CLK_ENABLE();
  __HAL_RCC_GPIOH_CLK_ENABLE();
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOE_CLK_ENABLE();

  /*Configure GPIO pin : KEY_Pin */
  GPIO_InitStruct.Pin = KEY_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_IT_FALLING;
  GPIO_InitStruct.Pull = GPIO_PULLUP;
  HAL_GPIO_Init(KEY_GPIO_Port, &GPIO_InitStruct);

  /* EXTI interrupt init*/
  HAL_NVIC_SetPriority(EXTI0_IRQn, 2, 0);
  HAL_NVIC_EnableIRQ(EXTI0_IRQn);

/* USER CODE BEGIN MX_GPIO_Init_2 */
/* USER CODE END MX_GPIO_Init_2 */
}

/* USER CODE BEGIN 4 */
/* TIM6 更新回调（1 ms）：只累加应用时间计数，不跑灯效、不消抖 */
void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim)
{
  if (htim->Instance == TIM6)
  {
    app_ms++;
  }
}

/* EXTI 回调：只记录 PE0 的候选边沿，不延时、不消抖、不跑灯效 */
void HAL_GPIO_EXTI_Callback(uint16_t GPIO_Pin)
{
  if (GPIO_Pin == KEY_Pin)
  {
    key_edge = 1U;
  }
}
/* USER CODE END 4 */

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

#ifdef  USE_FULL_ASSERT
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
