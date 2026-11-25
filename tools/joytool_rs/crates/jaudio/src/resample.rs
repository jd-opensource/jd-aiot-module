use crate::{AudioError, Result, SAMPLE_RATE};

/// 按 Python 规则线性插值到 16 kHz；`samples` 是单声道输入，返回新的 `i16` 样本。
pub fn resample_to_16k(samples: &[i16], source_rate: u32) -> Result<Vec<i16>>
{
    // 零采样率不能建立源采样轴。
    if source_rate == 0
    {
        return Err(AudioError::InvalidWav("WAV 采样率无效".into()));
    }

    // 空输入的输出数也是零，不构造无效的末尾索引。
    if samples.is_empty()
    {
        return Ok(Vec::new());
    }

    let output_count = rounded_output_count(samples.len(), source_rate)?;
    let mut output = Vec::with_capacity(output_count);
    for index in 0..output_count
    {
        output.push(interpolate_sample(samples, index, source_rate));
    }
    Ok(output)
}

/// 计算四舍五入且中点取偶的输出数；输入是源样本数和采样率，返回目标样本数。
fn rounded_output_count(sample_count: usize, source_rate: u32) -> Result<usize>
{
    let numerator = sample_count as u128 * u128::from(SAMPLE_RATE);
    let denominator = u128::from(source_rate);
    let quotient = numerator / denominator;
    let remainder = numerator % denominator;
    let rounded = quotient + u128::from(should_round_up(quotient, remainder, denominator));
    usize::try_from(rounded).map_err(|_| AudioError::InvalidWav("重采样后的样本数过大".into()))
}

/// 判断有理数余数如何进位；三个参数分别是商、余数、分母，返回是否加一。
fn should_round_up(quotient: u128, remainder: u128, denominator: u128) -> bool
{
    // 非中点时按距离选择较近整数。
    if remainder * 2 != denominator
    {
        return remainder * 2 > denominator;
    }

    // 恰好一半时取偶数商，与 Python `round` 一致。
    quotient % 2 == 1
}

/// 计算一个目标样本；`index` 是目标位置，`source_rate` 是源采样率，返回插值结果。
fn interpolate_sample(samples: &[i16], index: usize, source_rate: u32) -> i16
{
    let position = index as u128 * u128::from(source_rate);
    let left = ((position / u128::from(SAMPLE_RATE)) as usize).min(samples.len() - 1);
    let fraction = (position % u128::from(SAMPLE_RATE)) as i64;
    let right = (left + 1).min(samples.len() - 1);
    let numerator = i64::from(samples[left]) * (i64::from(SAMPLE_RATE) - fraction)
        + i64::from(samples[right]) * fraction;
    (numerator.div_euclid(i64::from(SAMPLE_RATE))) as i16
}

#[cfg(test)]
mod tests
{
    use super::*;

    #[test]
    // 8 kHz 到 16 kHz 应在相邻样本中点插值，并重复末尾样本。
    fn upsamples_with_linear_interpolation()
    {
        let input = [0, 1000, -1000, 2000];
        let output = resample_to_16k(&input, 8000).expect("有效采样率应转换成功");
        assert_eq!(output, [0, 500, 1000, 0, -1000, 500, 2000, 2000]);
    }

    #[test]
    // 负数插值使用向下取整，-0.5 应得到 -1 而不是零。
    fn floors_negative_interpolation_like_python()
    {
        let output = resample_to_16k(&[-1, 0], 8000).expect("有效采样率应转换成功");
        assert_eq!(output, [-1, -1, 0, 0]);
    }

    #[test]
    // 32 kHz 三个样本对应 1.5 个输出，中点取偶得到两个。
    fn rounds_output_count_to_even()
    {
        let output = resample_to_16k(&[10, 20, 30], 32000).expect("有效采样率应转换成功");
        assert_eq!(output, [10, 30]);
    }

    #[test]
    // 单样本在 32 kHz 对应 0.5 个输出，中点取偶得到零。
    fn rounds_half_down_to_even_zero()
    {
        let output = resample_to_16k(&[123], 32000).expect("有效采样率应转换成功");
        assert!(output.is_empty());
    }

    #[test]
    // 已经是 16 kHz 时逐样本保持不变，包括有符号满幅边界。
    fn keeps_native_rate_samples_unchanged()
    {
        let input = [-32768, -1, 0, 1, 32767];
        let output = resample_to_16k(&input, 16000).expect("原生采样率应转换成功");
        assert_eq!(output, input);
    }

    #[test]
    // 空输入产生空输出，但零采样率仍应报错。
    fn handles_empty_input_and_rejects_zero_rate()
    {
        assert!(resample_to_16k(&[], 8000).expect("空输入应有效").is_empty());
        assert!(matches!(
            resample_to_16k(&[1], 0),
            Err(AudioError::InvalidWav(_))
        ));
    }
}
