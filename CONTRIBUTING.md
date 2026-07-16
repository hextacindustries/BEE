# Contributing to PROJECT BEE

We love contributions! Whether you're reporting bugs, suggesting features, or submitting code, you're helping make the BEE swarm better.

## Code of Conduct

Be respectful, inclusive, and assume good intent. Harassment or discrimination will not be tolerated.

## Getting Started

1. **Fork** the repo
2. **Clone** your fork: `git clone https://github.com/[your-username]/PROJECT-BEE.git`
3. **Create a branch:** `git checkout -b feature/my-feature`
4. **Make changes** and test locally
5. **Commit** with clear messages: `git commit -m "Add XYZ feature"`
6. **Push** to your fork and **open a PR**

## What We're Looking For

- **Bug reports** — Found something broken? Open an issue with reproduction steps
- **Feature ideas** — Have a cool idea? Discuss in issues first before building
- **Code improvements** — Optimizations, modularity, documentation
- **Hardware variants** — Support for HelTec V3/4, other ESP32 boards
- **Mobile app enhancements** — UI/UX improvements, new controls
- **Documentation** — Examples, tutorials, protocol specs
- **3D case designs** — Alternative form factors, improvements

## Code Style

- **Firmware (C++):** Follow ESP-IDF conventions; use meaningful variable names; comment the *why*, not the *what*
- **Mobile app:** Consistent with existing codebase; prettier/linter before commit
- **Documentation:** Clear, concise, examples where helpful

## Testing

- Test locally before submitting PR
- If adding a security feature, explain test methodology
- Mention any known limitations

## Commit Messages

- First line: concise summary (under 50 chars)
- Blank line, then details if needed
- Reference issues: "Fixes #123" or "Related to #456"

Example:
```
Add CSI motion detection toggle

- Passive WiFi tripwire mode
- Real-time alerts to mesh
- Optional feature, no perf impact
Fixes #89
```

## Pull Request Process

1. Describe what your PR does and why
2. Link related issues
3. Mention if this is a launch-blocker or post-launch feature
4. Be open to feedback — we'll iterate together

## Questions?

- Open an issue for discussion
- Check existing issues/PRs first (might already be addressed)
- For security concerns, email privately before opening public issue

Thanks for contributing! 🐝
