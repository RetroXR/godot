def can_build(env, platform):
    return True


def get_opts(platform):
    from SCons.Variables import BoolVariable

    return [
        BoolVariable(
            "etcpak_export_templates",
            "Enable S3TC and ETC image compression in export template builds (increases binary size)",
            # RetroXR: on for Android, where the Quest compresses PDF pages and scraped art to ETC2
            # at run time (Image.compress); it replaces the 4.7.2 branch's etc2-encoder patch.
            platform == "android",
        ),
    ]


def configure(env):
    pass
