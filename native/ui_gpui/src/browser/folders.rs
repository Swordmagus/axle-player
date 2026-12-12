use std::{
    collections::{BTreeMap, HashMap},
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
    path.to_string_lossy().trim_end_matches(['\\', '/']).replace('/', "\\").to_lowercase()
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

pub(super) fn index(roots: &[PathBuf], videos: &[MediaItem]) -> Vec<VideoFolder> {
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
    for (parent, count) in direct {
        if connect(&mut nodes, parent)
            && let Some(node) = nodes.get_mut(&key(parent))
        {
            node.count += count;
        }
    }

    // The canonical parent key is a strict prefix of a child's key. Reverse
    // key order therefore visits descendants before adding to their parent.
    let mut folders = Vec::with_capacity(nodes.len());
    while let Some((_, node)) = nodes.pop_last() {
        let parent = node.parent.as_ref().and_then(|key| nodes.get_mut(key)).map(|parent| {
            parent.count += node.count;
            parent.path.clone()
        });
        let title = node.path.file_name().unwrap_or(node.path.as_os_str())
            .to_string_lossy().into_owned();
        folders.push(VideoFolder { path: node.path, parent, title, count: node.count });
    }
    folders.reverse();
    folders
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
        assert_eq!(find(&inner).count, 2);
        assert_eq!(find(&inner).path, inner);
        assert_eq!(find(&inner).parent, Some(root.join("series")));
        assert_eq!(find(&root.join("series")).parent, Some(root.clone()));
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
    }
}

