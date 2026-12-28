# Sourced: the default ReactOS userland of the tests and bundles (0149). The one-commit tree
# (not/upstream.conf's ROS_ONE_COMMIT, built by tools/ros-system32.sh or tools/not-onsite.sh, patched
# throughout: a COMMIT file beside system32), else, where it is not built, the pinned ISO tree with
# Rainyday's patched DLLs laid over (ros-patched). ROS_SYSTEM32 set but empty stays empty (rulswtest:
# ReactOS from the ISO), as it becomes when neither tree is there; ROS_PATCHED set, even empty, stays as
# it is (unset and no ros-patched: none).
ros_one_tree=${ROS_ONE_TREE:-/scratch/rainyday/ros-2f40c31-sys}
if [[ -z ${ROS_SYSTEM32+x} ]]; then
  if [[ -d $ros_one_tree/system32 ]]; then ROS_SYSTEM32=$ros_one_tree/system32
  elif [[ -d /scratch/rainyday/ros-iso/system32 ]]; then ROS_SYSTEM32=/scratch/rainyday/ros-iso/system32
  else ROS_SYSTEM32=; fi                # (neither built, as in a fresh clone: ReactOS from ROS_ISO, rulswtest's own way)
fi
if [[ -z ${ROS_PATCHED+x} ]]; then
  if [[ -n $ROS_SYSTEM32 && -f $ROS_SYSTEM32/../COMMIT ]] || [[ ! -d /scratch/rainyday/ros-patched ]]; then ROS_PATCHED=
  else ROS_PATCHED=/scratch/rainyday/ros-patched; fi
fi
export ROS_SYSTEM32 ROS_PATCHED
