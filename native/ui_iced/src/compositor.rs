//! DX12 supplies the UI swap chain to our DirectComposition tree, instead
//! of presenting it to the HWND beneath the decoder's visual.
use crate::{
    Session,
    renderer::Renderer,
    trace,
    video::{Layer, Scene},
};
use iced::{Color, window::raw_window_handle::RawWindowHandle};
use iced_wgpu::{
    graphics::{
        self, Shell, Viewport,
        compositor::{self, SurfaceError},
    },
    wgpu,
};
use std::rc::Rc;
use windows::{Win32::Graphics::DirectComposition::IDCompositionVisual, core::Interface};

type Surface = wgpu::Surface<'static>;
const FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Bgra8UnormSrgb;
const ALPHA: wgpu::CompositeAlphaMode = wgpu::CompositeAlphaMode::PreMultiplied;

fn error(message: impl std::fmt::Display) -> graphics::Error {
    graphics::Error::BackendError(format!("Iced DX12 composition: {message}"))
}

fn hwnd(window: &impl compositor::Window) -> Result<usize, graphics::Error> {
    match window.window_handle().map_err(error)?.as_raw() {
        RawWindowHandle::Win32(handle) => Ok(handle.hwnd.get() as usize),
        _ => Err(error("a Windows client is required")),
    }
}

fn bind(
    instance: &wgpu::Instance,
    visual: &IDCompositionVisual,
) -> Result<Surface, graphics::Error> {
    // wgpu's DX12 implementation AddRefs this IDCompositionVisual for the
    // lifetime of the surface. The composition device remains on the UI thread.
    unsafe {
        instance.create_surface_unsafe(wgpu::SurfaceTargetUnsafe::CompositionVisual(
            visual.as_raw(),
        ))
    }
    .map_err(error)
}

fn configuration(width: u32, height: u32) -> wgpu::SurfaceConfiguration {
    wgpu::SurfaceConfiguration {
        usage: wgpu::TextureUsages::RENDER_ATTACHMENT,
        format: FORMAT,
        width,
        height,
        alpha_mode: ALPHA,
        present_mode: wgpu::PresentMode::Fifo,
        view_formats: vec![],
        desired_maximum_frame_latency: 1,
    }
}

// Initialize only once. There is no active matte render loop.
fn fill_black(
    matte: &Surface,
    device: &wgpu::Device,
    queue: &wgpu::Queue,
) -> Result<(), graphics::Error> {
    matte.configure(device, &configuration(1, 1));
    let frame = matte.get_current_texture().map_err(error)?;
    let view = frame.texture.create_view(&Default::default());
    let mut encoder = device.create_command_encoder(&Default::default());
    drop(encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
        color_attachments: &[Some(wgpu::RenderPassColorAttachment {
            view: &view,
            depth_slice: None,
            resolve_target: None,
            ops: wgpu::Operations {
                load: wgpu::LoadOp::Clear(wgpu::Color::BLACK),
                store: wgpu::StoreOp::Store,
            },
        })],
        ..Default::default()
    }));
    queue.submit([encoder.finish()]);
    frame.present();
    Ok(())
}

// This comparison has exactly one window. Keep its layer on the compositor
// even when Iced replaces a lost UI surface. Drop the layer before the last
// reference to its borrowed decoder surface's owner and the native window.
pub struct Compositor {
    layer: Layer,
    active: Option<Rc<Session>>,
    _matte: Surface,
    instance: wgpu::Instance,
    device: wgpu::Device,
    engine: iced_wgpu::Engine,
    reconfigured: bool,
    settings: graphics::Settings,
    adapter: String,
    trace: Option<trace::Present>,
    owner: usize,
    _window: Box<dyn compositor::Window>,
}

impl graphics::Compositor for Compositor {
    type Renderer = Renderer;
    type Surface = Surface;

    async fn with_backend(
        settings: graphics::Settings,
        _: impl compositor::Display,
        window: impl compositor::Window,
        shell: Shell,
        _: Option<&str>,
    ) -> Result<Self, graphics::Error> {
        let owner = hwnd(&window)?;
        let layer = Layer::new(owner).map_err(error)?;
        let instance = wgpu::Instance::new(&wgpu::InstanceDescriptor {
            backends: wgpu::Backends::DX12,
            ..Default::default()
        });
        let matte = bind(&instance, &layer.matte)?;
        let adapter = instance
            .request_adapter(&wgpu::RequestAdapterOptions {
                compatible_surface: Some(&matte),
                power_preference: wgpu::PowerPreference::from_env()
                    .unwrap_or(wgpu::PowerPreference::HighPerformance),
                force_fallback_adapter: false,
            })
            .await
            .map_err(error)?;
        let capabilities = matte.get_capabilities(&adapter);
        if !capabilities.alpha_modes.contains(&ALPHA) || !capabilities.formats.contains(&FORMAT) {
            return Err(error("premultiplied BGRA composition is unavailable"));
        }
        let (device, queue) = adapter
            .request_device(&wgpu::DeviceDescriptor {
                required_limits: wgpu::Limits {
                    max_bind_groups: 2,
                    max_non_sampler_bindings: 2048,
                    ..wgpu::Limits::default()
                },
                memory_hints: wgpu::MemoryHints::MemoryUsage,
                ..Default::default()
            })
            .await
            .map_err(error)?;
        fill_black(&matte, &device, &queue)?;
        let engine = iced_wgpu::Engine::new(
            &adapter,
            device.clone(),
            queue,
            FORMAT,
            settings.antialiasing,
            shell,
        );
        Ok(Self {
            layer,
            active: None,
            _matte: matte,
            instance,
            device,
            engine,
            reconfigured: true,
            settings,
            adapter: adapter.get_info().name,
            trace: trace::Present::open().map_err(error)?,
            owner,
            _window: Box::new(window),
        })
    }

    fn create_renderer(&self) -> Renderer {
        Renderer::wrap(iced_wgpu::Renderer::new(
            self.engine.clone(),
            self.settings.default_font,
            self.settings.default_text_size,
        ))
    }

    fn create_surface<W: compositor::Window>(
        &mut self,
        window: W,
        width: u32,
        height: u32,
    ) -> Surface {
        assert_eq!(hwnd(&window).expect("Missing Windows client"), self.owner);
        let mut surface =
            bind(&self.instance, &self.layer.controls).expect("Could not bind the Iced UI visual");
        self.configure_surface(&mut surface, width, height);
        surface
    }

    fn configure_surface(&mut self, surface: &mut Surface, width: u32, height: u32) {
        if width > 0 && height > 0 {
            surface.configure(&self.device, &configuration(width, height));
            self.reconfigured = true;
        }
    }

    fn information(&self) -> compositor::Information {
        compositor::Information {
            adapter: self.adapter.clone(),
            backend: "DX12 DirectComposition".into(),
        }
    }

    fn present(
        &mut self,
        renderer: &mut Renderer,
        surface: &mut Surface,
        viewport: &Viewport,
        _: Color,
        on_pre_present: impl FnOnce(),
    ) -> Result<(), SurfaceError> {
        let tracing = self.trace.is_some();
        let begin = trace::stamp(tracing);
        let frame = std::mem::take(&mut renderer.frame);
        let scene = Scene {
            width: viewport.physical_width(),
            height: viewport.physical_height(),
            source: frame.source,
            opacity: frame.chrome.opacity,
            caption_revision: frame.caption_revision,
        };
        // The decoder continues to update its visual directly. Once the UI
        // is hidden, a progress poll alone needs no GPU work. Cue changes
        // (including clears) still need to present a new transparent UI frame.
        if !self.reconfigured && self.layer.hidden_unchanged(scene) {
            return Ok(());
        }
        let fail = |reason: String| {
            if let Some(session) = frame.session.as_ref().or(self.active.as_ref()) {
                let _ = session.error.set(reason);
            }
        };
        let composition_error = |e| {
            fail(format!("Could not compose playback ({e})"));
            SurfaceError::Other
        };

        self.layer.stage(scene).map_err(composition_error)?;
        let mut render = None;
        iced_wgpu::window::compositor::present(
            &mut renderer.ui,
            surface,
            viewport,
            Color::TRANSPARENT,
            || {
                render = trace::stamp(tracing);
                on_pre_present();
            },
        )
        .inspect_err(|e| fail(format!("Could not present controls ({e})")))?;
        let present = trace::stamp(tracing);
        // Commit immediately after the UI flip. The returns are CPU submission
        // timestamps. Only a capture can establish what DWM displayed together.
        self.layer.commit(scene).map_err(composition_error)?;
        let commit = trace::stamp(tracing);
        self.reconfigured = false;
        if let Some(log) = &mut self.trace
            && let Err(e) = log.record(scene, &frame, [begin, render, present, commit])
        {
            fail(format!("Could not record frame timing ({e})"));
        }
        self.active = frame.session;
        Ok(())
    }

    fn screenshot(&mut self, renderer: &mut Renderer, viewport: &Viewport, _: Color) -> Vec<u8> {
        // The offscreen Iced screenshot contains UI only. Use WGC for playback.
        renderer.ui.screenshot(viewport, Color::TRANSPARENT)
    }
}
