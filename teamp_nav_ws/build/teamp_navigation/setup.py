from setuptools import setup

package_name = 'teamp_navigation'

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
    description='Python-based 2D navigation stack for RDK robot',
    license='MIT',
    extras_require={
        'test': ['pytest'],
    },
    entry_points={
        'console_scripts': [
            'navigation_node = teamp_navigation.navigation_node:main',
        ],
    },
)
