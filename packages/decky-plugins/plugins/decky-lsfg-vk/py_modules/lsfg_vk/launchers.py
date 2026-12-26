"""ArmDeck launcher integration helpers for decky-lsfg-vk.

ArmDeck does not provide an external launcher options manager for lsfg-vk,
so launch options are always managed by the plugin itself.
"""


def launch_options_managed() -> bool:
    return False
