//! Map document points (including non-zero crop box origins) onto a bounded raster.
//! The cap limits peak per-page memory use even for very tall PDFs or retina zoom.

const MAX_SIDE: u32 = 8192;
const MAX_PIXELS: u32 = 8 * 1024 * 1024;

pub(super) struct Raster {
    pub width: u32,
    pub height: u32,
    pub matrix: [f64; 6],
}

impl Raster {
    pub fn new([left, top, right, bottom]: [f64; 4], width_px: u32) -> Result<Self, String> {
        let w = right - left;
        let h = bottom - top;
        if !(w > 0. && h > 0. && w.is_finite() && h.is_finite()) || width_px == 0 {
            return Err("无效的页面或画布尺寸".into());
        }
        // Reserve enough pixels for rounding both dimensions to the nearest
        // integer. Each contributes at most half of the opposite side.
        let scale = (width_px.min(MAX_SIDE) as f64 / w)
            .min(MAX_SIDE as f64 / h)
            .min(((MAX_PIXELS - MAX_SIDE) as f64 / (w * h)).sqrt());
        let matrix = [scale, 0., 0., scale, -left * scale, -top * scale];
        if scale as f32 <= 0. || !matrix.iter().all(|&n| (n as f32).is_finite()) {
            return Err("页面坐标超出渲染范围".into());
        }
        Ok(Self {
            width: ((w * scale).round() as u32).max(1),
            height: ((h * scale).round() as u32).max(1),
            matrix,
        })
    }

    pub fn point(&self, x: f64, y: f64) -> (f64, f64) {
        let [scale, _, _, _, dx, dy] = self.matrix;
        (x * scale + dx, y * scale + dy)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn highlight_uses_same_origin_and_scale_as_page() {
        let raster = Raster::new([-10., 20., 390., 620.], 800).unwrap();
        assert_eq!((raster.width, raster.height), (800, 1200));
        assert_eq!(raster.point(-10., 20.), (0., 0.));
        assert_eq!(raster.point(190., 320.), (400., 600.));
    }

    #[test]
    fn huge_pages_fit_a_bounded_surface() {
        let raster = Raster::new([0., 0., 600., 1e8], 4500).unwrap();
        assert_eq!(raster.height, MAX_SIDE);
        let raster = Raster::new([0., 0., 500., 500.], u32::MAX).unwrap();
        assert_eq!(raster.width, raster.height);
        for height in 1..10_000 {
            let raster = Raster::new([0., 0., 500., height as f64], u32::MAX).unwrap();
            assert!(raster.width * raster.height <= MAX_PIXELS);
        }
    }

    #[test]
    fn invalid_dimensions_are_rejected() {
        assert!(Raster::new([0., 0., 0., 1.], 100).is_err());
        assert!(Raster::new([0., 0., f64::INFINITY, 1.], 100).is_err());
        assert!(Raster::new([0., 0., 5., 5.], 0).is_err());
        assert!(Raster::new([0., 0., 5., f64::NAN], 100).is_err());
    }
}
