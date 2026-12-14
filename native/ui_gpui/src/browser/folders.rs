use std::{
    collections::{BTreeMap, HashMap},
    ops::Deref,
    path::{Path, PathBuf},
};
use super::{MediaItem, VideoFolder};

struct Node {
    path: PathBuf,
    parent: Option<String>,
    count: usize,
}

impl Node {
    fn new(path: PathBuf) -> Self {
        let parent = path.parent().map(key);
        Self { path, parent, count: 0 }
    }
}

// Match the library's case-insensitive folder policy. Keep the first spelling
// for display. This works only on the paths returned by the bounded scanner,
// and never resolves links, traverses the disk or follows a reparse point.
fn key(path: &Path) -> String {
    let text = path.to_string_lossy();
    let path = text.trim_end_matches(['\\', '/']);
    if path.contains('/') {
        path.replace('/', "\\").to_lowercase()
    } else {
        path.to_lowercase()
    }
}

pub(super) fn same(a: &Path, b: &Path) -> bool {
    a == b || key(a) == key(b)
}

fn connect(nodes: &mut BTreeMap<String, Node>, folder: &Path) -> bool {
    let mut missing = Vec::new();
    for ancestor in folder.ancestors() {
        let id = key(ancestor);
        if nodes.contains_key(&id) {
            for (id, path) in missing {
                nodes.insert(id, Node::new(path));
            }
            return true;
        }
        missing.push((id, ancestor.to_owned()));
    }
    false
}

// IDs are stable for the lifetime of a scan. Sorting the video vector does
// not invalidate these lookups. Only distinct parent paths consume entries.
#[derive(Default)]
pub struct Index {
    rows: Vec<VideoFolder>,
    ids: HashMap<String, usize>,
    media_parents: HashMap<PathBuf, usize>,
}

impl Deref for Index {
    type Target = [VideoFolder];
    fn deref(&self) -> &Self::Target { &self.rows }
}

impl Index {
    pub(super) fn find(&self, path: &Path) -> Option<usize> {
        self.ids.get(&key(path)).copied()
    }

    pub(super) fn media_parent(&self, path: &Path) -> Option<usize> {
        self.media_parents.get(path.parent()?).copied()
    }

    pub(super) fn descendants(&self, roots: impl IntoIterator<Item = usize>) -> Vec<bool> {
        let mut selected = vec![false; self.rows.len()];
        for root in roots { selected[root] = true; }
        for (id, folder) in self.rows.iter().enumerate() {
            if folder.parent.is_some_and(|parent| selected[parent]) {
                selected[id] = true;
            }
        }
        selected
    }
}

pub(super) fn index(roots: &[PathBuf], videos: &[MediaItem]) -> Index {
    let mut nodes = BTreeMap::new();
    for path in roots.iter().filter_map(|root| std::path::absolute(root).ok()) {
        nodes.entry(key(&path)).or_insert_with(|| Node::new(path));
    }

    // Connect nested configured roots to their nearest configured ancestor
    // before adding files. Stop at the first already interned parent.
    let configured = nodes.values().map(|node| node.path.clone()).collect::<Vec<_>>();
    for root in configured {
        if let Some(parent) = root.parent() {
            connect(&mut nodes, parent);
        }
    }

    // A deep album with many items does one ancestor walk per distinct
    // parent. Files shared by overlapping roots were deduplicated upstream.
    let mut direct = HashMap::<&Path, usize>::new();
    for item in videos {
        if let Some(parent) = item.path.parent() {
            *direct.entry(parent).or_default() += 1;
        }
    }
    // Preserve the original deterministic spelling of case aliases. Sort the
    // distinct parents once instead of tree-comparing every file's components.
    let mut direct = direct.into_iter().collect::<Vec<_>>();
    direct.sort_unstable_by_key(|&(parent, _)| parent);
    for &(parent, count) in &direct {
        if connect(&mut nodes, parent)
            && let Some(node) = nodes.get_mut(&key(parent))
        {
            node.count += count;
        }
    }

    // A parent key is a strict prefix, so parents precede descendants. The
    // reverse pass rolls counts up and the forward pass expands selections.
    let mut rows = Vec::with_capacity(nodes.len());
    let mut ids = HashMap::with_capacity(nodes.len());
    for (id, node) in nodes {
        let parent = node.parent.as_ref().and_then(|key| ids.get(key)).copied();
        let title = node.path.file_name().unwrap_or(node.path.as_os_str())
            .to_string_lossy().into_owned();
        ids.insert(id, rows.len());
        rows.push(VideoFolder { path: node.path, parent, title, direct_count: node.count, count: node.count });
    }
    for id in (0..rows.len()).rev() {
        if let Some(parent) = rows[id].parent {
            let count = rows[id].count;
            rows[parent].count += count;
        }
    }
    let media_parents = direct.into_iter()
        .filter_map(|(path, _)| Some((path.to_owned(), *ids.get(&key(path))?)))
        .collect();
    Index { rows, ids, media_parents }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn overlapping_and_case_aliased_roots_are_connected_and_counted_once() {
        let root = std::path::absolute("FolderIndexTest").unwrap();
        let inner = root.join("series").join("season");
        let roots = [root.clone(), inner.clone(), root.join("SERIES").join("Season")];
        let files = [root.join("same.mp4"), inner.join("same.mp4"),
            inner.join("other.mp4"), root.join("other").join("same.mp4")]
            .into_iter().map(MediaItem::new).collect::<Vec<_>>();
        let folders = index(&roots, &files);
        assert_eq!(folders.len(), 4);
        let find = |path: &Path| folders.iter().find(|f| same(&f.path, path)).unwrap();
        assert_eq!(find(&root).count, 4);
        assert_eq!(find(&root).direct_count, 1);
        assert_eq!(find(&root.join("series")).direct_count, 0);
        assert_eq!(find(&inner).direct_count, 2);
        assert_eq!(find(&inner).count, 2);
        assert_eq!(find(&inner).path, inner);
        assert_eq!(find(&inner).parent, folders.find(&root.join("series")));
        assert_eq!(find(&root.join("series")).parent, folders.find(&root));
        let refreshed = index(&roots, &files[..1]);
        assert_eq!(refreshed.iter().find(|f| f.path == root).unwrap().count, 1);
        assert_eq!(refreshed.iter().find(|f| f.path == inner).unwrap().count, 0);
        assert!(!refreshed.iter().any(|f| f.path == root.join("other")));
    }

    #[test]
    fn deep_and_wide_index_at_scan_limit_does_not_invent_outside_parents() {
        let root = std::path::absolute("DEEP").unwrap();
        let path = (0..30).fold(root.clone(), |path, i| path.join(i.to_string()));
        let sample = MediaItem::new(path.join("sample.mp4"));
        let mut files = (0..5_000).map(|i| {
            let mut item = sample.clone();
            item.path = path.join(format!("dir{}",i%100)).join(format!("{i}.mp4"));
            item
        }).collect::<Vec<_>>();
        files.push(MediaItem::new(root.parent().unwrap().join("outside.mp4")));
        let folders = index(std::slice::from_ref(&root), &files);
        assert_eq!(folders.len(), 131);
        assert_eq!(folders[0].count, 5_000);
        assert_eq!(folders[0].parent, None);
        assert_eq!(folders.iter().find(|f| f.path == path.join("dir2")).unwrap().count, 50);
        assert_eq!(folders.media_parents.len(), 100);
        let selected = folders.descendants([folders.find(&path.join("dir2")).unwrap()]);
        assert_eq!(files.iter().filter(|item|
            folders.media_parent(&item.path).is_some_and(|id| selected[id])
        ).count(), 50);
        let all = folders.descendants([0]);
        assert_eq!(files.iter().filter(|item|
            folders.media_parent(&item.path).is_some_and(|id| all[id])
        ).count(), 5_000);
    }
}

