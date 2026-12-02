# AI 使用记录

> 课程要求：保留一条有代表性的提问与 AI 给出的建议，注明采纳内容与核验方法。
> 说明：以下提问与本工程实际开发过程一致（AI 助手为 DeepSeek Harness 内的编码助手）。

## 一、我提出的问题（代表性）

> “实验要求：K1 接 PE0、下降沿 EXTI 只记录候选事件，主循环以 1 ms 节拍采样、连续约 20 ms 低电平
> 确认按下，按住不放只切一次，连续约 20 ms 高电平确认释放后才允许下一次按下。
> 我在 EXTI 回调里只写了 `key_edge = 1;`，主循环里用 `if (key_edge) { key_edge = 0; ... }` 取走标志。
> 这样写行不行？还有哪些地方容易出错（比如中断和主循环同时访问这个变量）？”

## 二、AI 给出的关键建议

1. **标志的语义要写清楚**：一个 `key_edge` 只表示“至少发生过一次候选边沿”，不表示次数。
   如果两次按下发生在主循环取走标志之前，会被合并成一次——这是该结构固有的限制，报告里要写出来。
2. **“读 + 清零”必须放进短临界区**，不能只靠 `volatile`：

   ```c
   uint32_t primask = __get_PRIMASK();
   __disable_irq();
   edge = key_edge;  key_edge = 0U;
   __set_PRIMASK(primask);   /* 恢复原状态，而不是 __enable_irq() */
   ```

3. **消抖不能放在中断里**：20 ms 需要“等”，中断里既不能延时也不该跑灯效；中断只置标志，
   消抖与模式切换放主循环的 1 ms 服务槽。
4. **按住不放只切一次**要靠“锁定 + 释放确认”两个状态：确认按下后置 `key_locked`，
   必须连续 20 ms 高电平才解锁；抖动期间只清零计数、不立刻放弃，否则真实按下会被抖动打断。
5. **灯效不要用 `HAL_Delay(5)`**：用 `app_ms` 差值判断，主循环不阻塞，按键响应不被拖慢；
   主循环偶尔被拉长时用 `while` 把欠下的更新补齐。

## 三、采纳情况

| 建议 | 是否采纳 | 采纳后的实现位置 |
| --- | --- | --- |
| 标志语义 + 单标志不记次数 | 采纳 | `Core/Src/main.c` 中 `key_edge` 注释、报告思考题⑤ |
| 短临界区取走标志（保存/恢复 PRIMASK） | **采纳** | `App_TakeKeyEdge()` |
| 消抖放主循环、中断不延时 | **采纳** | `HAL_GPIO_EXTI_Callback()` 只置标志；`App_Service1ms()` 做 20 ms 消抖 |
| 锁定 + 释放确认 | **采纳** | `key_locked` / `key_armed` / `key_press_cnt` / `key_release_cnt` |
| 用时间差代替 `HAL_Delay` | **采纳** | `App_EffectUpdate()` 的 `while ((now - effect_tick) >= ...)` |
| AI 建议“在中断里直接消抖并切换模式” | **未采纳** | 与实验要求（回调只记录候选事件）冲突，且会拉长中断 |

## 四、核验方法

1. **编译核验**：Keil MDK 编译 0 Error / 0 Warning（`MDK-ARM/build.log`）。
2. **代码走查**：确认全工程只有一份 `HAL_TIM_PeriodElapsedCallback`、一份 `HAL_GPIO_EXTI_Callback`
   （`grep -rn "HAL_GPIO_EXTI_Callback\|HAL_TIM_PeriodElapsedCallback" Core/`）。
3. **临界区检查**：确认 `key_edge` 的所有写入都在中断里、所有“读+清”都在 `App_TakeKeyEdge()` 里，
   且被 `__disable_irq()/__set_PRIMASK()` 包住。
4. **板上行为核验**：长按 K1 约 2 s 只切换一次；连续快速按两次能切换两次；
   呼吸/闪烁期间按键能立即切换——与报告第六节测试记录逐条对照。
5. **参数自洽**：手算 `800 / BREATH_STEP × BREATH_UPDATE_MS × 2` 与录像数出的呼吸周期对照；
   手算 `168 MHz / 21 / 800 = 10 kHz` 与示波器（若有）对照。

## 五、我对 AI 输出的修改

- AI 初版把呼吸起始值设为 800（从上往下），实测切换瞬间会“先跳亮再变暗”，改为**从 0 开始向上**，
  并在 `App_EnterMode()` 里同时重置方向与计时基准。
- AI 初版建议用 `HAL_TIM_Base_Start_IT(&htim10)` 产生更新中断来改 CCR1，这会无谓占用中断，
  改为**TIM10 不开中断**，只由主循环按 `app_ms` 改 CCR1。
