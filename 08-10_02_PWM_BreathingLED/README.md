# 08-10_02_PWM_BreathingLED

实验四：PWM 调光与按键控制呼吸灯（STM32F407ZET6 + STM32CubeMX + Keil MDK + STM32F4 HAL）

- LED：L7 → **PF6** → **TIM10_CH1（AF3）**，**低电平点亮**
- 按键：K1 → **PE0**，上拉输入，按下为低，**下降沿触发 EXTI0**
- 时基：**TIM6** 更新中断 **1 ms**（APB1 定时器时钟 84 MHz，PSC=83，ARR=999）
- PWM：**TIM10_CH1 10 kHz**（APB2 定时器时钟 168 MHz，PSC=20，ARR=799），
  向上计数 + PWM Mode 1 + 低电平有效 + CCR1 预装载，**不使用 TIM10 中断**

## 快速上手

1. 用 STM32CubeMX 打开 `08-10_02_PWM_BreathingLED.ioc` 可查看/修改配置（`Project > Generate Code`
   只会改写 USER CODE 区外的代码，`App_*` 应用逻辑全部写在 USER CODE 区内，不会被覆盖）。
2. 用 Keil uVision5 打开 `MDK-ARM/08-10_02_PWM_BreathingLED.uvprojx`，`F7` 编译，`F8` 下载。
3. 命令行编译（可选）：

   ```
   "C:\Keil_v5\UV4\UV4.exe" -b "08-10_02_PWM_BreathingLED.uvprojx" -o "build.log"
   ```

   本工程实测结果：`0 Error(s), 0 Warning(s)`，`Code=6170 RO-data=442 RW-data=40 ZI-data=1776`。
   注意：**不要加 `-j0`**，本机 Keil 加该参数会以 0xC0000005 崩溃；偶发一次崩溃时重跑同一条命令即可。

## 三种灯效（上电默认常亮）

| 模式 | 名称 | 行为 | 参数 |
| --- | --- | --- | --- |
| 0 | 常亮 | CCR1 保持 800，有效低电平 100% | — |
| 1 | 闪烁 | CCR1 在 800 与 0 之间翻转 | 翻转间隔 500 ms，完整周期约 1 s |
| 2 | 呼吸 | CCR1 每 5 ms ±4，在 0…800 往返 | 完整周期约 2 s（基础版） |

按键 K1 每有效按下一次，模式按 **0 → 1 → 2 → 0** 循环；按住不放只切换一次，
必须连续约 20 ms 高电平确认释放后才允许下一次。

## 需要改参数时（都在 `Core/Src/main.c` 的 `USER CODE BEGIN PD` 区）

| 宏 | 默认 | 作用 |
| --- | --- | --- |
| `BREATH_SLOW_VARIANT` | `0` | `0` = 2 s 基础版（步长 4）；`1` = 4 s 验证版（步长 2） |
| `BREATH_STEP` | 由上一行决定 | 呼吸每次 CCR1 变化量（4 或 2） |
| `BREATH_UPDATE_MS` | `5` | 呼吸更新间隔（ms） |
| `BLINK_TOGGLE_MS` | `500` | 闪烁翻转间隔（ms），完整周期 = 2 倍 |
| `DUTY_TEST_MODE` | `0` | `1` = 任务1 固定占空比测试（每 2 s 循环 0/200/400/800，停用灯效与按键） |
| `KEY_EDGE_FALLBACK_MS` | `50` | 边沿兜底确认窗口（ms）。`0` = 关闭，只按“连续 20 ms 低电平”确认按下 |

两个呼吸版本都保持 **PWM 10 kHz、CCR1 范围 0…800、TIM6 节拍 1 ms**，只改“每次变化步长”，
不改时基也不改 PWM 频率：

- 2 s 基础版：800 / 4 = 200 步，200 × 5 ms = 1000 ms 单程 → 约 2 s
- 4 s 验证版：800 / 2 = 400 步，400 × 5 ms = 2000 ms 单程 → 约 4 s

## 目录

```
08-10_02_PWM_BreathingLED.ioc   CubeMX 工程（TIM6 + TIM10 + EXTI0）
Core/Inc, Core/Src              main.c / main.h / stm32f4xx_it.c / stm32f4xx_hal_msp.c ...
Drivers                          STM32F4 HAL + CMSIS
MDK-ARM                          Keil 工程、启动文件、编译输出（Objects 可删）
docs                             实验报告、AI 使用记录、时钟树截图
```

## 程序结构一句话

EXTI 回调只置“有候选边沿”标志 → TIM6 回调只累加 1 ms 计数 → 主循环在 1 ms 服务槽里
用短临界区取走标志、做 20 ms 消抖与模式切换 → 达到时间条件时只改 CCR1 →
PWM 波形由 TIM10 硬件持续输出，主循环不延时、不翻 GPIO。
