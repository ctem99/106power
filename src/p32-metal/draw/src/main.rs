//! p32-draw scenes <scene.json>...: draws each scene of scenes.py through metal2vulkan's runtime on the first Vulkan device the
//! loader gives; the image goes beside it as <name>.vulkan.raw.
//! p32-draw linked <RenderBox.metallib>: makes the pipeline state of each fragment function of RenderBox that calls a function
//! linked to it (custom_blend, custom_fn), with each visible function of the same type the library has.

use metal2vulkan::library::{FunctionConstantValue, FunctionConstantValues, FunctionStage};
use metal2vulkan::metal::{DataType, VertexFormat};
use metal2vulkan::pipeline::{LinkedFunction, LinkedFunctions, VertexAttributeDescriptor, VertexBufferLayoutDescriptor, VertexDescriptor};
use metal2vulkan_runtime as rt;
use serde_json::Value;
use std::cell::RefCell;
use std::collections::{BTreeMap, HashMap};

type Result<T> = std::result::Result<T, Box<dyn std::error::Error>>;

struct Gpu {
    device: rt::Device,
    next: RefCell<(u32, u32, HashMap<[u64; 2], u32>)>,
}

impl Gpu {
    fn open() -> Result<Gpu> {
        let instance = rt::Instance::new(&[])?;
        let physical = instance.physical_devices()?.into_iter().next().ok_or("no Vulkan device")?;
        let device = rt::Device::new(&physical, rt::DeviceOptions::default())?;
        for class in [rt::IndexClass::Texture, rt::IndexClass::Sampler] {
            let range = class.range();
            device.grant_indices(class, range.start, range.end - range.start)?;
        }
        let first = (rt::IndexClass::Texture.range().start, rt::IndexClass::Sampler.range().start);
        Ok(Gpu { device, next: RefCell::new((first.0, first.1, HashMap::new())) })
    }

    fn texture(&self) -> u32 {
        let mut n = self.next.borrow_mut();
        n.0 += 1;
        n.0
    }

    fn sampler(&self) -> u32 {
        let mut n = self.next.borrow_mut();
        n.1 += 1;
        n.1
    }

    fn state(&self, d: &rt::RenderPipelineDescriptor) -> std::result::Result<rt::RenderPipelineState, rt::Error> {
        let state = self.device.new_render_pipeline_state(d, |samplers| {
            let mut n = self.next.borrow_mut();
            Ok(samplers.iter().map(|s| match s {
                rt::NumberedSampler::Constexpr(words) => match n.2.get(words) {
                    Some(&i) => i,
                    None => {
                        n.1 += 1;
                        let i = n.1;
                        n.2.insert(*words, i);
                        i
                    }
                },
                _ => 0,
            }).collect())
        })?;
        state.finish_pipeline()?;
        Ok(state)
    }
}

fn hex(v: &Value) -> Vec<u8> {
    let s = v.as_str().unwrap_or("");
    (0..s.len() / 2).map(|i| u8::from_str_radix(&s[2 * i..2 * i + 2], 16).unwrap()).collect()
}

fn n(v: &Value) -> u32 {
    v.as_u64().unwrap_or(0) as u32
}

fn function(lib: &rt::Library, name: &Value, constants: &Value) -> Result<rt::FunctionDescriptor> {
    let mut d = rt::FunctionDescriptor::new(lib.function(name.as_str().ok_or("no name")?)?);
    let mut values = FunctionConstantValues::defaults();
    for c in constants.as_array().into_iter().flatten() {
        values = values.with_index(n(&c[0]), FunctionConstantValue::new(DataType::Bool, hex(&c[2])));
    }
    if !values.is_empty() {
        d.constants = values;
        d.specialized = true;
    }
    Ok(d)
}

fn scene(gpu: &Gpu, path: &str) -> Result<()> {
    let s: Value = serde_json::from_str(&std::fs::read_to_string(path)?)?;
    let size = n(&s["size"]);
    let lib = rt::Library::parse(&std::fs::read(s["library"].as_str().ok_or("no library")?)?)?;
    let mut pd = rt::RenderPipelineDescriptor::new(rt::StageSource::Function(function(&lib, &s["vertex"], &s["vertex_constants"])?));
    pd.fragment = Some(rt::StageSource::Function(function(&lib, &s["fragment"], &s["constants"])?));
    let mut vd = VertexDescriptor::new();
    for a in s["layout"]["attributes"].as_array().into_iter().flatten() {
        let format = match a[1].as_str() {
            Some("Float4") => VertexFormat::Float4,
            Some("Float2") => VertexFormat::Float2,
            _ => VertexFormat::Float,
        };
        vd.attributes.insert(n(&a[0]), VertexAttributeDescriptor::new(format, n(&a[2]), 0));
    }
    vd.layouts.insert(0, VertexBufferLayoutDescriptor::new(Some(n(&s["layout"]["stride"]))));
    pd.vertex_descriptor = Some(vd);
    let target = |usage| -> Result<rt::Texture> {
        let mut d = rt::TextureDescriptor::new(rt::TextureType::Type2D, rt::PixelFormat::BGRA8Unorm, size, size);
        d.usage = usage;
        d.storage_mode = rt::StorageMode::Private;
        Ok(gpu.device.new_texture(&d, Some(gpu.texture()))?)
    };
    let mut rp = rt::RenderPassDescriptor::default();
    let mut first = None;
    for i in 0..n(&s["targets"]) as usize {
        let t = target(rt::TextureUsage::RENDER_TARGET | rt::TextureUsage::SHADER_READ)?;
        first.get_or_insert(t.clone());
        pd.color_attachments[i] = Some(rt::ColorAttachmentDescriptor::new(rt::PixelFormat::BGRA8Unorm));
        let c = &mut rp.color_attachments[i];
        c.texture = Some(t);
        c.load_action = rt::LoadAction::Clear;
        c.store_action = rt::StoreAction::Store;
        c.clear_color = rt::ClearColor::new(0.0, 0.0, 0.0, 0.0);
    }
    let state = gpu.state(&pd)?;
    let mut textures = Vec::new();
    for (k, t) in s["textures"].as_object().into_iter().flatten() {
        let format = match t["format"].as_str() {
            Some("RGBA16Float") => rt::PixelFormat::RGBA16Float,
            _ => rt::PixelFormat::BGRA8Unorm,
        };
        let (w, h) = (n(&t["width"]), n(&t["height"]));
        let mut d = rt::TextureDescriptor::new(rt::TextureType::Type2D, format, w, h);
        d.usage = rt::TextureUsage::SHADER_READ;
        let texture = gpu.device.new_texture(&d, Some(gpu.texture()))?;
        let data = std::fs::read(t["file"].as_str().ok_or("no file")?)?;
        let region = rt::Region { origin: [0; 3], size: [w, h, 1] };
        texture.replace_region(region, 0, 0, data.as_slice().into(), n(&t["row"]).into(), 0)?;
        textures.push((k.parse::<u32>()?, texture));
    }
    let mut samplers = Vec::new();
    for k in s["samplers"].as_object().into_iter().flatten() {
        let mut d = rt::SamplerDescriptor::new();
        d.min_filter = rt::SamplerMinMagFilter::Linear;
        d.mag_filter = rt::SamplerMinMagFilter::Linear;
        samplers.push((k.0.parse::<u32>()?, gpu.device.new_sampler_state(&d, gpu.sampler())?));
    }
    let length = u64::from(size) * u64::from(size) * 4;
    let block = gpu.device.take_block(rt::MemoryClass::Shared, length)?;
    let out = gpu.device.new_buffer(block.id, 0, length, Some(0))?;
    let queue = gpu.device.new_command_queue(4)?;
    let cb = queue.command_buffer()?;
    let mut en = cb.render_command_encoder(&rp)?;
    en.set_render_pipeline_state(&state)?;
    en.set_vertex_bytes(&hex(&s["vertices"]), 0)?;
    for (k, v) in s["vertex_buffers"].as_object().into_iter().flatten() {
        en.set_vertex_bytes(&hex(v), k.parse()?)?;
    }
    for (k, v) in s["fragment_buffers"].as_object().into_iter().flatten() {
        en.set_fragment_bytes(&hex(v), k.parse()?)?;
    }
    for (k, t) in &textures {
        en.set_fragment_texture(Some(t), *k)?;
    }
    for (k, t) in &samplers {
        en.set_fragment_sampler_state(Some(t), *k)?;
    }
    en.draw_primitives(rt::PrimitiveType::TriangleStrip, 0, 4, 1, 0)?;
    en.end_encoding();
    let mut blit = cb.blit_command_encoder()?;
    let layout = rt::BufferLayout { offset: 0, bytes_per_row: u64::from(size) * 4, bytes_per_image: 0 };
    let from = rt::TexturePlace { slice: 0, level: 0, origin: [0; 3] };
    blit.copy_from_texture_to_buffer(&first.ok_or("no target")?, from, [size, size, 1], &out, layout)?;
    blit.end_encoding();
    cb.commit()?;
    cb.wait_until_completed()?;
    let at = out.contents().ok_or("no contents")?;
    // SAFETY: the buffer is `length` bytes of host memory, and the work that wrote it has completed.
    let image = unsafe { std::slice::from_raw_parts(at.as_ptr(), length as usize) };
    std::fs::write(path.replace(".json", ".vulkan.raw"), image)?;
    println!("{path}: drawn; notes {:?}", state.precision_notes().iter().map(|n| n.code()).collect::<Vec<_>>());
    Ok(())
}

/// A draw with nothing bound, for a driver told to make its code and not run it (patches/mesa-compile-only.diff).
fn draw_nothing(gpu: &Gpu, state: &rt::RenderPipelineState, colors: usize, depth: bool) -> Result<()> {
    let target = |format| -> Result<rt::Texture> {
        let mut d = rt::TextureDescriptor::new(rt::TextureType::Type2D, format, 4, 4);
        d.usage = rt::TextureUsage::RENDER_TARGET;
        d.storage_mode = rt::StorageMode::Private;
        let index = (format != rt::PixelFormat::Depth32Float).then(|| gpu.texture());
        Ok(gpu.device.new_texture(&d, index)?)
    };
    let mut rp = rt::RenderPassDescriptor::default();
    (rp.render_target_width, rp.render_target_height, rp.default_raster_sample_count) = (4, 4, 1);
    for c in &mut rp.color_attachments[..colors] {
        c.texture = Some(target(rt::PixelFormat::RGBA16Float)?);
    }
    if depth {
        rp.depth_attachment.texture = Some(target(rt::PixelFormat::Depth32Float)?);
    }
    let cb = gpu.device.new_command_queue(1)?.command_buffer()?;
    let mut en = cb.render_command_encoder(&rp)?;
    en.set_render_pipeline_state(state)?;
    en.draw_primitives(rt::PrimitiveType::Triangle, 0, 3, 1, 0)?;
    en.end_encoding();
    cb.commit()?;
    cb.wait_until_completed()?;
    Ok(())
}

fn linked(gpu: &Gpu, path: &str) -> Result<()> {
    let lib = rt::Library::parse(&std::fs::read(path)?)?;
    let names = |stage| lib.functions().filter(|f| f.stage == stage).map(|f| f.name.to_owned()).collect::<Vec<_>>();
    let visible: Vec<String> = names(FunctionStage::Visible).into_iter().filter(|n| n.ends_with("_v1")).collect();
    let mut ways: Vec<(String, usize, bool)> = Vec::new();
    for colors in [1, 2, 3, 4, 0] {
        for depth in [false, true] {
            ways.extend(names(FunctionStage::Vertex).into_iter().map(|v| (v, colors, depth)));
        }
    }
    // The constant 0 of RenderBox's functions is a uint4 of bits: none, each one, all.
    let states: Vec<u128> = [0, u128::MAX].into_iter().chain((0..128).map(|b| 1 << b)).collect();
    let set = |d: &mut rt::FunctionDescriptor, bits: u128| {
        d.constants = FunctionConstantValues::defaults()
            .with_index(0, FunctionConstantValue::new(DataType::UInt4, bits.to_le_bytes()));
        d.specialized = true;
    };
    let (mut whole, mut total, mut drawn, mut answers) = (0, 0, 0, BTreeMap::<String, Vec<String>>::new());
    let all = names(FunctionStage::Fragment);
    for fragment in &all {
        let mut made = 0;
        for v in &visible {
            for &bits in if v == &visible[0] { &states[..] } else { &states[..2] } {
                let mut f = rt::FunctionDescriptor::new(lib.function(fragment)?);
                set(&mut f, bits);
                let mut l = LinkedFunctions::new();
                for symbol in ["custom_blend", "custom_fn"] {
                    l = l.with_private_function(LinkedFunction::new(lib.function(v)?).with_specialized_name(symbol));
                }
                f = f.with_linked(l);
                // Neither the vertex function nor the attachments it is drawn with are named in the library: the first
                // combination it takes, the last good one first.
                let mut why = String::new();
                let found = ways.iter().position(|(vertex, colors, depth)| {
                    let Ok(x) = lib.function(vertex) else { return false };
                    let mut x = rt::FunctionDescriptor::new(x);
                    set(&mut x, bits);
                    let mut pd = rt::RenderPipelineDescriptor::new(rt::StageSource::Function(x));
                    pd.fragment = Some(rt::StageSource::Function(f.clone()));
                    for c in &mut pd.color_attachments[..*colors] {
                        *c = Some(rt::ColorAttachmentDescriptor::new(rt::PixelFormat::RGBA16Float));
                    }
                    if *depth {
                        pd.depth_format = Some(rt::PixelFormat::Depth32Float);
                    }
                    match gpu.state(&pd) {
                        Ok(state) => {
                            if bits == 0 && std::env::var_os("LP_COMPILE_ONLY").is_some() {
                                match draw_nothing(gpu, &state, *colors, *depth) {
                                    Ok(()) => drawn += 1,
                                    Err(e) => answers.entry(format!("not drawn: {e}")).or_default().push(fragment.clone()),
                                }
                            }
                            true
                        }
                        Err(e) => {
                            let e = e.to_string();
                            let e = e.split_once(": ").map_or(e.clone(), |(_, e)| e.to_owned());
                            if why.is_empty() || !(e.contains("arying") || e.contains("ColorAttachment")) {
                                why = e;
                            }
                            false
                        }
                    }
                });
                if let Some(at) = found {
                    let way = ways.remove(at);
                    ways.insert(0, way);
                    made += 1;
                } else {
                    answers.entry(why).or_default().push(format!("{fragment}({bits:#x},{v})"));
                }
            }
        }
        whole += usize::from(made == states.len() + 2 * (visible.len() - 1));
        total += made;
    }
    println!("{} fragment functions, {whole} made with every linked function and state tried; {total} pipelines, {drawn} drawn with nothing bound", all.len());
    for (k, v) in answers {
        println!("  {} {k}: {}", v.len(), v.join(" "));
    }
    Ok(())
}

fn main() -> Result<()> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let gpu = Gpu::open()?;
    match args.first().map(String::as_str) {
        Some("scenes") => {
            for p in &args[1..] {
                if let Err(e) = scene(&gpu, p) {
                    println!("{p}: {e}");
                }
            }
            Ok(())
        }
        Some("linked") => linked(&gpu, &args[1]),
        _ => Err("scenes <scene.json>... | linked <metallib>".into()),
    }
}
