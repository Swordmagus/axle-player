use crate::Engine;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct NativeDiagnostic {
    pub generation: u64,
    pub sequence: u64,
    /// Number of evicted records between the requested cursor and this record.
    pub missed: u64,
    pub age_ms: u64,
    pub engine: Engine,
    pub cause: &'static str,
    pub severity: &'static str,
    pub file: &'static str,
    pub line: u32,
    pub function: String,
    pub code_domain: Option<&'static str>,
    pub code: Option<u32>,
}

#[repr(C)]
pub(crate) struct Raw {
    generation: u64,
    sequence: u64,
    missed: u64,
    age_ms: u64,
    engine: u32,
    cause: u32,
    severity: u32,
    file: u32,
    line: u32,
    domain: u32,
    code: u32,
    function: [u8; 64],
}
const _: () = assert!(std::mem::size_of::<Raw>() == 128);

impl Raw {
    pub(crate) fn decode(self) -> Option<NativeDiagnostic> {
        const FILES: &[&str] = &[
            "",
            "native/src/playback_controller.cpp",
            "native/src/directshow_backend.cpp",
            "native/src/isolated_vlc_backend.cpp",
            "native/src/vlc_backend.cpp",
            "native/src/mpc_backend.cpp",
            "native/ui_gpui/bridge.cpp",
        ];
        const CAUSES: &[&str] = &[
            "",
            "backend-error",
            "source-rejected",
            "source-unavailable",
            "runtime-missing",
            "worker-launch",
            "worker-exit",
            "worker-timeout",
            "worker-reported-error",
            "transport-rejected",
            "decoder-or-output",
            "graph-operation",
            "graph-error-event",
            "retirement",
            "initialization",
            "graph-open",
            "worker-transport",
        ];
        if self.file == 0 || self.cause == 0 || self.line == 0 || self.sequence == 0 {
            return None;
        }
        let length = self.function.iter().position(|&c| c == 0)?;
        let function = self.function.get(..length)?;
        if function.is_empty()
            || !function
                .iter()
                .all(|c| c.is_ascii_alphanumeric() || matches!(c, b'_' | b'~' | b'(' | b')'))
        {
            return None;
        }
        let domain = match self.domain {
            0 => None,
            1 => Some("hresult"),
            2 => Some("win32"),
            3 => Some("process-exit"),
            _ => return None,
        };
        Some(NativeDiagnostic {
            generation: self.generation,
            sequence: self.sequence,
            missed: self.missed,
            age_ms: self.age_ms,
            engine: match self.engine {
                1 => Engine::Vlc,
                2 => Engine::MpcNative,
                3 => Engine::Mpc,
                _ => return None,
            },
            severity: match self.severity {
                1 => "error",
                2 => "warning",
                _ => return None,
            },
            cause: CAUSES.get(self.cause as usize)?,
            file: FILES.get(self.file as usize)?,
            line: self.line,
            function: String::from_utf8(function.to_vec()).ok()?,
            code_domain: domain,
            code: domain.map(|_| self.code),
        })
    }
}
