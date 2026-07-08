from setuptools import setup

package_name = 'teamp_serial_bridge'

setup(
    name=package_name,
    version='1.0.0',
    packages=[package_name],
    data_files=[
        ('share/ament_index/resource_index/packages',
         ['resource/' + package_name]),
        ('share/' + package_name, ['package.xml']),
    ],
    install_requires=['setuptools'],
    zip_safe=True,
    maintainer='RDK User',
    maintainer_email='user@rdk.local',
    description='RDK serial bridge for STM32 motor controller',
    license='MIT',
    extras_require={
        'test': ['pytest'],
    },
    entry_points={
        'console_scripts': [
            'serial_bridge_node = teamp_serial_bridge.serial_bridge_node:main',
        ],
    },
)
